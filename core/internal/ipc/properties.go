// SPDX-License-Identifier: MPL-2.0

package ipc

import (
	"context"
	"errors"
	"fmt"
	"io/fs"
	"os"
	"slices"

	"github.com/DirHatch/dirhatch/core/internal/accounts"
	"github.com/DirHatch/dirhatch/core/internal/ipcpb"
	"github.com/DirHatch/dirhatch/core/internal/localfs"
	"github.com/DirHatch/dirhatch/core/internal/remote"
	"github.com/DirHatch/dirhatch/core/internal/transfer"
	"github.com/DirHatch/dirhatch/core/internal/vfs"
)

// Error codes of changeAttributes.
const (
	CodeUnknownUser  = "unknown_user"
	CodeUnknownGroup = "unknown_group"
)

// entries are the entries of a folder that a request is about.
type entries struct {
	fsys  vfs.FS
	conn  *remote.Connection
	dir   string
	names []string
}

// entries finds the entries names in dir. Without names it is dir itself:
// an entry of its parent, with links in dir's path followed. names stays
// empty for a root folder.
func (s *Server) entries(connection uint64, dir string, names []string) (entries, error) {
	fsys, conn, dir, err := s.location(connection, dir)
	if err != nil {
		return entries{}, err
	}
	e := entries{fsys: fsys, conn: conn, dir: dir, names: names}
	if len(names) > 0 {
		return e, nil
	}
	if resolver, ok := fsys.(vfs.RealPather); ok {
		if real, err := resolver.RealPath(dir); err == nil {
			e.dir = real
		}
	}
	if parent := fsys.Dir(e.dir); parent != e.dir {
		e.dir, e.names = parent, []string{fsys.Base(e.dir)}
	}
	return e, nil
}

// error answers a request that failed with err.
func (e entries) error(err error) *ipcpb.Response {
	switch {
	case e.conn != nil && e.conn.Lost():
		return errorResponse(remote.CodeConnectionLost,
			fmt.Sprintf("the connection to %s was lost", e.conn.Target.Label()))
	case errors.Is(err, context.Canceled):
		return errorResponse(localfs.CodeCancelled, "cancelled")
	case errors.Is(err, fs.ErrNotExist):
		return errorResponse(localfs.CodeNotFound, err.Error())
	case errors.Is(err, fs.ErrPermission):
		return errorResponse(localfs.CodePermissionDenied, err.Error())
	}
	return jobError(err)
}

func (e entries) accounts() accounts.Accounts {
	if e.conn == nil {
		return accounts.Local{}
	}
	return e.conn.Accounts()
}

// user returns who the file operations run as. known is false if a server
// does not list the user in its account files; then root is a guess.
func (e entries) user(a accounts.Accounts) (uid uint32, known, root bool) {
	switch {
	case e.conn == nil:
		id := os.Getuid()
		if id < 0 { // Windows
			return 0, false, false
		}
		return uint32(id), true, id == 0 // #nosec G115 -- a uid has 32 bits
	case e.conn.IsLend():
		return 0, true, true
	}
	name := e.conn.Target.User
	uid, known = a.UserID(name)
	return uid, known, known && uid == 0 || !known && name == "root"
}

func (s *Server) properties(ctx context.Context, req *ipcpb.PropertiesRequest) *ipcpb.Response {
	e, err := s.entries(req.GetConnectionId(), req.GetDir(), req.GetNames())
	if err != nil {
		return remoteError(err)
	}
	var infos []fs.FileInfo
	var names []string
	if len(e.names) == 0 { // a root folder
		info, err := e.fsys.Lstat(e.dir)
		if err != nil {
			return e.error(err)
		}
		infos, names = []fs.FileInfo{info}, []string{e.dir}
	} else {
		found, err := transfer.Lstats(ctx, e.fsys, e.dir, e.names)
		if err != nil {
			return e.error(err)
		}
		for _, name := range e.names {
			if info := found[name]; info != nil {
				infos, names = append(infos, info), append(names, name)
			}
		}
		if len(infos) == 0 {
			return e.error(&fs.PathError{Op: "open", Path: e.fsys.Join(e.dir, e.names[0]), Err: fs.ErrNotExist})
		}
	}
	p := &ipcpb.PropertiesResponse{Location: e.dir, Count: uint64(len(infos))}
	if len(infos) == 1 {
		e.describe(p, names[0], infos[0])
	}
	e.summarize(p, infos)
	if len(e.names) == 0 {
		// Changing the root folder would only do harm.
		p.CanChangeMode, p.CanChangeUser, p.CanChangeGroup = false, false, false
	}
	return &ipcpb.Response{Body: &ipcpb.Response_Properties{Properties: p}}
}

// describe adds what is only shown for one entry.
func (e entries) describe(p *ipcpb.PropertiesResponse, name string, info fs.FileInfo) {
	p.Name = name
	p.Type = modeType(info.Mode())
	p.ModifiedUnixMs = info.ModTime().UnixMilli()
	if info.Mode()&fs.ModeSymlink != 0 {
		path := e.fsys.Join(e.dir, name)
		p.LinkTarget, _ = e.fsys.Readlink(path)
		if target, err := e.fsys.Stat(path); err == nil {
			p.TargetType = modeType(target.Mode())
		}
	}
}

// summarize adds what the entries have in common.
func (e entries) summarize(p *ipcpb.PropertiesResponse, infos []fs.FileInfo) {
	var uids, gids []uint32
	p.HasOwner, p.ModeAll = true, 0o7777
	for _, info := range infos {
		uid, gid, ok := vfs.Owner(info)
		p.HasOwner = p.HasOwner && ok
		if !slices.Contains(uids, uid) {
			uids = append(uids, uid)
		}
		if !slices.Contains(gids, gid) {
			gids = append(gids, gid)
		}
		if info.Mode()&fs.ModeSymlink != 0 {
			p.Links++
			continue
		}
		if info.IsDir() {
			p.Folders++
		} else if info.Mode().IsRegular() {
			p.Size += uint64(max(info.Size(), 0))
		}
		mode := vfs.UnixMode(info.Mode())
		p.ModeAll &= mode
		p.ModeAny |= mode
	}
	p.HasMode = p.HasOwner && p.Links < p.Count
	if !p.HasMode {
		p.ModeAll, p.ModeAny = 0, 0
	}
	if !p.HasOwner {
		return
	}
	a := e.accounts()
	if p.SameUser = len(uids) == 1; p.SameUser {
		p.Uid, p.User = uids[0], a.User(uids[0])
	}
	if p.SameGroup = len(gids) == 1; p.SameGroup {
		p.Gid, p.Group = gids[0], a.Group(gids[0])
	}
	me, known, root := e.user(a)
	owner := root || !known || len(uids) == 1 && uids[0] == me
	// A server cannot change the owner of a link itself.
	ownable := p.HasMode || e.conn == nil
	p.CanChangeMode = owner && p.HasMode
	p.CanChangeGroup = owner && ownable
	p.CanChangeUser = root && ownable
}

func modeType(mode fs.FileMode) ipcpb.DirEntry_Type {
	switch {
	case mode.IsRegular():
		return ipcpb.DirEntry_TYPE_FILE
	case mode.IsDir():
		return ipcpb.DirEntry_TYPE_DIRECTORY
	case mode&fs.ModeSymlink != 0:
		return ipcpb.DirEntry_TYPE_SYMLINK
	default:
		return ipcpb.DirEntry_TYPE_OTHER
	}
}

func (s *Server) measure(ctx context.Context, req *ipcpb.MeasureRequest, emit func(*ipcpb.Event)) *ipcpb.Response {
	e, err := s.entries(req.GetConnectionId(), req.GetDir(), req.GetNames())
	if err != nil {
		return remoteError(err)
	}
	message := func(m transfer.Measured) *ipcpb.MeasureProgress {
		return &ipcpb.MeasureProgress{Files: uint64(max(m.Files, 0)), Folders: uint64(max(m.Folders, 0)),
			Bytes: uint64(max(m.Bytes, 0)), Unreadable: uint64(max(m.Unreadable, 0))}
	}
	names := e.names
	if len(names) == 0 { // a root folder
		infos, err := e.fsys.ReadDir(e.dir)
		if err != nil {
			return e.error(err)
		}
		for _, info := range infos {
			if e.fsys.CheckName(info.Name()) == nil {
				names = append(names, info.Name())
			}
		}
	}
	m, err := transfer.Measure(ctx, e.fsys, e.dir, names, func(m transfer.Measured) {
		emit(&ipcpb.Event{Body: &ipcpb.Event_MeasureProgress{MeasureProgress: message(m)}})
	})
	if err == nil && e.conn != nil && e.conn.Lost() {
		err = fs.ErrClosed // the numbers are not complete
	}
	if err != nil {
		return e.error(err)
	}
	if len(e.names) == 0 {
		m.Folders++
	}
	return &ipcpb.Response{Body: &ipcpb.Response_Measure{Measure: message(m)}}
}

// anchors returns the folders that a job on these local entries starts in
// (vfs.NewTree): their folder. That one must be readable. /home may be not,
// while the user can still change /home/me: then the entries themselves are
// the anchors, and are found by path. That is only safe if nobody else can
// put a link in their place.
func (e entries) anchors() []string {
	root, err := os.OpenRoot(e.dir)
	if err == nil {
		_ = root.Close()
	}
	if !errors.Is(err, fs.ErrPermission) {
		return []string{e.dir}
	}
	trusted := []uint32{0}
	if uid, known, _ := e.user(nil); known {
		trusted = append(trusted, uid)
	}
	guard := vfs.NewGuard(e.fsys, trusted...)
	var anchors []string
	for _, name := range e.names {
		p := e.fsys.Join(e.dir, name)
		info, err := e.fsys.Lstat(p)
		if err != nil || guard.CheckEntry(e.dir, info, nil) != nil {
			return []string{e.dir}
		}
		anchors = append(anchors, p)
	}
	return anchors
}

func (s *Server) changeAttributes(ctx context.Context, id uint64, req *ipcpb.ChangeAttributesRequest,
	emit func(*ipcpb.Event)) *ipcpb.Response {
	e, err := s.entries(req.GetConnectionId(), req.GetDir(), req.GetNames())
	if err != nil {
		return remoteError(err)
	}
	if len(e.names) == 0 {
		return errorResponse(CodeUnsupported, "the root folder cannot be changed here")
	}
	attributes := transfer.Attributes{ModeMask: req.GetModeMask() & 0o7777, Mode: req.GetMode(),
		Recursive: req.GetRecursive(), ExecuteIfAny: req.GetExecuteIfAny()}
	isLend := e.conn != nil && e.conn.IsLend()
	var a accounts.Accounts
	if req.GetUser() != "" || req.GetGroup() != "" || e.conn != nil && !isLend {
		a = e.accounts()
	}
	if req.GetUser() != "" || req.GetGroup() != "" {
		if name := req.GetUser(); name != "" {
			uid, ok := accounts.Resolve(name, a.UserID)
			if !ok {
				return errorResponse(CodeUnknownUser, fmt.Sprintf("there is no user %q", name))
			}
			attributes.UID = &uid
		}
		if name := req.GetGroup(); name != "" {
			gid, ok := accounts.Resolve(name, a.GroupID)
			if !ok {
				return errorResponse(CodeUnknownGroup, fmt.Sprintf("there is no group %q", name))
			}
			attributes.GID = &gid
		}
	}
	srcGuard := guard(e.fsys, e.conn)
	if e.conn != nil && !isLend {
		// Signed in as root, a link put in an entry's place is as dangerous
		// as in a root panel.
		if _, _, root := e.user(a); root {
			srcGuard = vfs.NewGuard(e.fsys, 0)
		}
	}
	return s.runJob(ctx, id, emit, []*remote.Connection{e.conn},
		func(opts transfer.Options) (transfer.Result, error) {
			opts.Src, opts.SrcDir, opts.Names = e.fsys, e.dir, e.names
			opts.SrcGuard = srcGuard
			if e.conn == nil {
				tree, done := vfs.NewTree(e.anchors()...)
				defer done()
				opts.Src = tree
			}
			return transfer.Change(ctx, opts, attributes)
		})
}
