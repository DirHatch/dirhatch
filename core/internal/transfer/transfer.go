// SPDX-License-Identifier: MPL-2.0

// Package transfer copies and moves files between two file systems (the
// local disk and servers, in any combination).
package transfer

import (
	"context"
	"crypto/rand"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"strings"
	"sync"
	"time"

	"github.com/DirHatch/dirhatch/core/internal/vfs"
)

// Error codes for errors that stop the whole operation.
const (
	CodeCancelled  = "cancelled"
	CodeIntoItself = "into_itself"
	CodeSameFile   = "same_file"
	CodeNotFolder  = "not_a_folder"
	CodeFailed     = "transfer_failed"
)

// Error stops the whole operation.
type Error struct {
	Code string
	Err  error
}

func (e *Error) Error() string { return e.Err.Error() }
func (e *Error) Unwrap() error { return e.Err }

// ErrCancelled is returned by Ask to stop the operation.
var ErrCancelled = errors.New("cancelled")

// Options describes one copy or move.
type Options struct {
	Src    vfs.FS
	SrcDir string
	Names  []string // entries of SrcDir to copy
	Dst    vfs.FS
	// Dest is a folder to copy into. If it does not exist and one entry is
	// copied, it is the entry's new name; with several entries the folder
	// is created.
	Dest string
	Move bool
	// SameFS: Src and Dst are the same file system, so a move can rename.
	SameFS bool
	// Copier, if set, copies the data of files from Src to Dst (both on one
	// server) there, instead of through this computer.
	Copier vfs.Copier

	// Ask answers a question; it returns ErrCancelled to stop.
	Ask func(ctx context.Context, q Question) (Answer, error)
	// Progress is called at most every ProgressInterval, and at the end.
	Progress func(Progress)
	// Pause, if set, holds the copy while paused.
	Pause *Gate
	// SrcGuard and DstGuard, if set (root panels), check each folder the
	// operation creates, removes, or renames entries in on that side. A
	// folder that other users can change is asked about (Unsafe).
	SrcGuard, DstGuard *vfs.Guard
}

// ProgressInterval is how often Progress is called while copying.
var ProgressInterval = 100 * time.Millisecond

// Progress of an operation. Totals are known once Scanning is false.
type Progress struct {
	Scanning   bool
	FilesTotal int64
	BytesTotal int64
	FilesDone  int64
	BytesDone  int64
	// Current is the source path being copied.
	Current string
	// Direct: copied by a program on the source server (no pausing).
	Direct bool
	// Method is that program: "rsync" or "scp".
	Method string
	// OnServer: the server copies the data itself (Options.Copier); it does
	// not pass through this computer.
	OnServer bool
}

// QuestionKind tells what a question is about.
type QuestionKind int

const (
	// Exists: the destination already exists.
	Exists QuestionKind = iota + 1
	// Failed: copying one entry failed.
	Failed
	// Unsafe: a root panel would work in the folder Src, which other users
	// can change (Err says who): they could swap a folder for a link.
	// Continue or Skip.
	Unsafe
)

// Question asks the user what to do.
type Question struct {
	Kind     QuestionKind
	Src, Dst string
	// Exists: both entries.
	SrcInfo, DstInfo fs.FileInfo
	// Failed: why.
	Err error
	// Direct: the answer applies to the whole copy, and Rename is not
	// possible. OverwriteOnly: only Overwrite (or cancelling) is.
	Direct        bool
	OverwriteOnly bool
}

// Action answers a question.
type Action int

const (
	Skip Action = iota + 1
	Overwrite
	// OverwriteIfNewer overwrites when the source was modified later.
	OverwriteIfNewer
	// Rename copies under NewName (Exists), or under a free name like
	// "name (2).txt" when applied to all.
	Rename
	Retry
	// Continue works in an Unsafe folder anyway.
	Continue
)

// Answer to a question. All applies it to later questions of the same
// kind (Exists: any action; Failed: Skip; Unsafe: any action).
type Answer struct {
	Action  Action
	NewName string
	All     bool
}

// Result of an operation.
type Result struct {
	Files   int64 // copied or moved
	Bytes   int64
	Skipped int64 // existing entries the user chose to keep
	Errors  int64 // entries skipped after an error
}

type job struct {
	Options
	ctx      context.Context
	progress Progress
	last     time.Time
	result   Result
	onExists *Answer
	onError  *Answer
	onUnsafe *Answer
}

// Run copies or moves Names from SrcDir to Dest.
func Run(ctx context.Context, opts Options) (Result, error) {
	j := newJob(ctx, opts)
	return j.finish(j.run())
}

func newJob(ctx context.Context, opts Options) *job {
	j := &job{Options: opts, ctx: ctx}
	if j.Pause == nil {
		j.Pause = &Gate{}
	}
	return j
}

// finish reports the last progress and returns the result of a job that
// ended with err.
func (j *job) finish(err error) (Result, error) {
	j.progress.Current = ""
	j.report(true)
	if err != nil && (errors.Is(err, ErrCancelled) || j.ctx.Err() != nil) {
		return j.result, &Error{Code: CodeCancelled, Err: errors.New("cancelled")}
	}
	var fatal *Error
	if err != nil && !errors.As(err, &fatal) {
		err = &Error{Code: CodeFailed, Err: err}
	}
	return j.result, err
}

type item struct {
	src, dst string
	// caseRename: dst is src with other upper and lower case, on a disk
	// that ignores case, so dst already "exists" as src itself.
	caseRename bool
	// badName: the entry cannot have its name at the destination; dst is
	// the folder.
	badName error
}

func (j *job) run() error {
	items, err := j.plan()
	if err != nil {
		return err
	}

	// A move on one file system renames what it can, without copying.
	if j.Move && j.SameFS {
		rest := items[:0]
		for _, it := range items {
			moved, err := j.tryRename(it)
			if err != nil {
				return err
			}
			if !moved {
				rest = append(rest, it)
			}
		}
		items = rest
	}

	j.progress.Scanning = true
	j.report(true)
	for _, it := range items {
		if err := j.scan(it.src, &j.progress); err != nil {
			return err
		}
	}
	j.progress.Scanning = false
	j.report(true)

	for _, it := range items {
		if it.badName != nil {
			if err := j.refuseTree(it.src, it.dst, it.badName); err != nil {
				return err
			}
			continue
		}
		if _, err := j.copyEntry(it.src, it.dst); err != nil {
			return err
		}
	}
	return nil
}

// plan works out where each entry goes and checks the destination.
func (j *job) plan() ([]item, error) {
	if len(j.Names) == 0 {
		return nil, nil
	}
	for _, name := range j.Names {
		if err := j.Src.CheckName(name); err != nil {
			return nil, &Error{Code: CodeInvalidName, Err: err}
		}
	}
	dest := j.Dest
	var rename string
	// Folders the job creates, removes, or renames entries in. stop is true
	// if the user skips one (then nothing is copied) or cancels.
	unsafe := func(g *vfs.Guard, dir string) (stop bool, err error) {
		ok, err := j.safe(g, dir)
		if err == nil && !ok {
			j.result.Errors += int64(len(j.Names))
		}
		return !ok || err != nil, err
	}
	if same, err := j.caseOnlyRename(); err != nil {
		return nil, err
	} else if same != nil {
		if stop, err := unsafe(j.SrcGuard, j.SrcDir); stop {
			return nil, err
		}
		return []item{*same}, nil
	}
	info, err := j.Dst.Stat(dest)
	switch {
	case err == nil && info.IsDir():
	case err == nil && len(j.Names) == 1:
		rename, dest = j.Dst.Base(dest), j.Dst.Dir(dest)
	case err == nil:
		return nil, &Error{Code: CodeNotFolder, Err: fmt.Errorf("%s is not a folder", j.Dest)}
	case errors.Is(err, fs.ErrNotExist) && len(j.Names) == 1:
		rename, dest = j.Dst.Base(dest), j.Dst.Dir(dest)
	case errors.Is(err, fs.ErrNotExist):
		if stop, err := unsafe(j.DstGuard, j.Dst.Dir(dest)); stop {
			return nil, err
		}
		if err := j.Dst.Mkdir(dest, 0o755); err != nil {
			return nil, &Error{Code: CodeFailed, Err: fmt.Errorf("creating %s: %w", dest, err)}
		}
	default:
		return nil, &Error{Code: CodeFailed, Err: err}
	}
	if stop, err := unsafe(j.DstGuard, dest); stop {
		return nil, err
	}
	if j.Move {
		if stop, err := unsafe(j.SrcGuard, j.SrcDir); stop {
			return nil, err
		}
	}

	if rename != "" {
		if err := j.Dst.CheckName(rename); err != nil {
			return nil, &Error{Code: CodeInvalidName, Err: err}
		}
	}

	items := make([]item, len(j.Names))
	for i, name := range j.Names {
		target := name
		if rename != "" {
			target = rename
		} else if err := j.Dst.CheckName(name); err != nil {
			items[i] = item{src: j.Src.Join(j.SrcDir, name), dst: dest, badName: err}
			continue
		}
		it := item{src: j.Src.Join(j.SrcDir, name), dst: j.Dst.Join(dest, target)}
		if j.SameFS {
			if it.src == it.dst {
				if j.Move {
					return nil, &Error{Code: CodeSameFile, Err: fmt.Errorf("%s is already there", it.src)}
				}
				return nil, &Error{Code: CodeSameFile, Err: fmt.Errorf("cannot copy %s onto itself", it.src)}
			}
			if inside(j.Src, it.dst, it.src) {
				return nil, &Error{Code: CodeIntoItself, Err: fmt.Errorf("cannot copy %s into itself", it.src)}
			}
		}
		items[i] = it
	}
	return items, nil
}

// caseOnlyRename handles one entry whose new name in the same folder
// differs only in upper and lower case (a.txt -> A.txt, dir -> DIR). On a
// disk that ignores case, the new name is the entry itself: a copy would
// overwrite it, and a move would put a folder into itself. It returns the
// item to move, or nil if this is not such a rename or the folder really has
// another entry with the new name (then the job goes on as usual).
func (j *job) caseOnlyRename() (*item, error) {
	if !j.SameFS || len(j.Names) != 1 || j.Dst.Dir(j.Dest) != j.SrcDir {
		return nil, nil
	}
	name, newName := j.Names[0], j.Dst.Base(j.Dest)
	if name == newName || !strings.EqualFold(name, newName) {
		return nil, nil
	}
	it := item{src: j.Src.Join(j.SrcDir, name), dst: j.Dest}
	if _, err := j.Dst.Lstat(it.dst); err != nil {
		return nil, nil // the disk keeps case: a normal rename
	}
	entries, err := j.Src.ReadDir(j.SrcDir)
	if err != nil {
		return nil, &Error{Code: CodeFailed, Err: err}
	}
	for _, e := range entries {
		if e.Name() == newName {
			return nil, nil // a different entry
		}
	}
	if !j.Move {
		return nil, &Error{Code: CodeSameFile,
			Err: fmt.Errorf("cannot copy %s onto itself: this disk ignores upper and lower case", it.src)}
	}
	it.caseRename = true
	return &it, nil
}

// renameCase renames it.src to it.dst through a temporary name, because
// some systems do nothing when only the case changes.
func (j *job) renameCase(it item) error {
	suffix := make([]byte, 4)
	rand.Read(suffix)
	tmp := j.Src.Join(j.Src.Dir(it.src), "."+j.Src.Base(it.src)+".dirhatch-"+hex.EncodeToString(suffix))
	if err := j.Src.Rename(it.src, tmp); err != nil {
		return &Error{Code: CodeFailed, Err: fmt.Errorf("renaming %s: %w", it.src, err)}
	}
	if err := j.Src.Rename(tmp, it.dst); err != nil {
		_ = j.Src.Rename(tmp, it.src)
		return &Error{Code: CodeFailed, Err: fmt.Errorf("renaming %s: %w", it.src, err)}
	}
	return nil
}

// inside reports whether p is below dir.
func inside(f vfs.FS, p, dir string) bool {
	for {
		parent := f.Dir(p)
		if parent == dir {
			return true
		}
		if parent == p {
			return false
		}
		p = parent
	}
}

// tryRename moves an entry by renaming it. false means it has to be copied.
func (j *job) tryRename(it item) (bool, error) {
	if err := j.ctx.Err(); err != nil {
		return false, err
	}
	if it.caseRename {
		if err := j.renameCase(it); err != nil {
			return false, err
		}
		j.result.Files++
		j.progress.FilesTotal++
		j.progress.FilesDone++
		j.report(false)
		return true, nil
	}
	srcInfo, err := j.Src.Lstat(it.src)
	if err != nil {
		return false, nil // reported when copying
	}
	dst := it.dst
	if dstInfo, err := j.Dst.Lstat(dst); err == nil {
		// An existing folder is merged by copying.
		if srcInfo.IsDir() || dstInfo.IsDir() {
			return false, nil
		}
		target, ok, err := j.resolveExists(it.src, dst, srcInfo, dstInfo)
		if err != nil {
			return false, err
		}
		if !ok {
			j.result.Skipped++
			return true, nil
		}
		dst = target
	}
	if err := j.Src.Rename(it.src, dst); err != nil {
		return false, nil // for example another disk: copy instead
	}
	j.result.Files++
	j.progress.FilesTotal++
	j.progress.FilesDone++
	j.report(false)
	return true, nil
}

// scan adds an entry to the totals in p.
func (j *job) scan(path string, p *Progress) error {
	if err := j.ctx.Err(); err != nil {
		return err
	}
	info, err := j.Src.Lstat(path)
	if err != nil {
		return nil // reported when copying
	}
	if !info.IsDir() {
		p.FilesTotal++
		p.BytesTotal += sizeOf(info)
		j.report(false)
		return nil
	}
	entries, err := j.Src.ReadDir(path)
	if err != nil {
		return nil
	}
	for _, e := range entries {
		if j.Src.CheckName(e.Name()) != nil {
			continue // reported when copying
		}
		if err := j.scan(j.Src.Join(path, e.Name()), p); err != nil {
			return err
		}
	}
	return nil
}

// copyEntry copies (or moves) one entry. done is true if the source was
// copied completely, so a move may remove it.
func (j *job) copyEntry(src, dst string) (done bool, err error) {
	if err := j.ctx.Err(); err != nil {
		return false, err
	}
	var info fs.FileInfo
	if err := j.retry(src, dst, func() (err error) { info, err = j.Src.Lstat(src); return }); err != nil {
		return false, j.skipped(err, 0, 0)
	}
	j.progress.Current = src

	switch {
	case info.IsDir():
		return j.copyDir(src, dst, info)
	case info.Mode().IsRegular(), info.Mode()&fs.ModeSymlink != 0:
		target, ok, err := j.checkExists(src, dst, info)
		if err != nil || !ok {
			return false, err
		}
		if info.Mode()&fs.ModeSymlink != 0 {
			err = j.retry(src, dst, func() error { return j.copyLink(src, target) })
		} else {
			err = j.retry(src, dst, func() error { return j.copyFile(src, target, info) })
		}
		if err != nil {
			return false, j.skipped(err, 1, sizeOf(info))
		}
		j.result.Files++
		j.progress.FilesDone++
		if j.Move {
			if err := j.retry(src, dst, func() error { return j.Src.Remove(src) }); err != nil {
				return false, j.skipped(err, 0, 0)
			}
		}
		j.report(false)
		return true, nil
	default:
		err := j.retry(src, dst, func() error {
			return fmt.Errorf("%s is a special file (device, socket, or pipe) and cannot be copied", src)
		})
		return false, j.skipped(err, 1, 0)
	}
}

func (j *job) copyDir(src, dst string, info fs.FileInfo) (bool, error) {
	err := j.retry(src, dst, func() error {
		existing, err := j.Dst.Lstat(dst)
		switch {
		case err == nil && existing.IsDir():
			return nil // merge
		case err == nil:
			return fmt.Errorf("%s exists and is not a folder", dst)
		}
		return j.Dst.Mkdir(dst, info.Mode().Perm()|0o700)
	})
	if err != nil {
		if !errors.Is(err, errSkipped) {
			return false, err
		}
		return false, j.skipTree(src)
	}
	// Entries are created in dst, and for a move removed from src.
	ok, err := j.safe(j.DstGuard, dst)
	if err == nil && ok && j.Move {
		ok, err = j.safe(j.SrcGuard, src)
	}
	if err != nil {
		return false, err
	}
	if !ok {
		return false, j.skipTree(src)
	}
	var entries []fs.FileInfo
	if err := j.retry(src, dst, func() (err error) { entries, err = j.Src.ReadDir(src); return }); err != nil {
		return false, j.skipped(err, 0, 0)
	}
	all := true
	for _, e := range entries {
		done, err := j.copyChild(src, dst, e.Name())
		if err != nil {
			return false, err
		}
		all = all && done
	}
	// After the entries, so adding them does not change the time again.
	j.Dst.Chmod(dst, info.Mode().Perm())
	j.Dst.Chtimes(dst, info.ModTime())
	if j.Move && all {
		if err := j.retry(src, dst, func() error { return j.Src.Remove(src) }); err != nil {
			return false, j.skipped(err, 0, 0)
		}
	}
	return all, nil
}

// copyChild copies the entry name of the folder src into the folder dst.
// The name comes from the source, which may be a hostile server: a name like
// ".." (or "..\\x" on Windows) would lead out of dst, so it is checked before
// it becomes part of a path.
func (j *job) copyChild(src, dst, name string) (done bool, err error) {
	if err := j.Src.CheckName(name); err != nil {
		return false, j.refuse(src, dst, err, 0, 0)
	}
	if err := j.Dst.CheckName(name); err != nil {
		return false, j.refuseTree(j.Src.Join(src, name), dst, err)
	}
	return j.copyEntry(j.Src.Join(src, name), j.Dst.Join(dst, name))
}

// refuse reports an entry that cannot be copied or removed because of its
// name. Trying again does not help, but the user can skip it or stop.
func (j *job) refuse(src, dst string, reason error, files, bytes int64) error {
	return j.skipped(j.retry(src, dst, func() error { return reason }), files, bytes)
}

// refuseTree is refuse for an entry that scan has counted.
func (j *job) refuseTree(src, dst string, reason error) error {
	var tree Progress
	if err := j.scan(src, &tree); err != nil {
		return err
	}
	return j.refuse(src, dst, reason, tree.FilesTotal, tree.BytesTotal)
}

// skipTree counts src and everything in it as skipped.
func (j *job) skipTree(src string) error {
	var tree Progress
	if err := j.scan(src, &tree); err != nil {
		return err
	}
	return j.skipped(errSkipped, tree.FilesTotal, tree.BytesTotal)
}

// safe checks dir with g before the job creates, removes, or renames
// entries in it, and asks about a folder that other users can change. It
// returns false if the user skips the folder.
func (j *job) safe(g *vfs.Guard, dir string) (bool, error) {
	if g == nil {
		return true, nil
	}
	return j.askUnsafe(g, dir, func() error { return g.Check(dir) })
}

// askUnsafe runs check, one of g's checks of dir, until it passes (true) or
// the user skips the folder (false).
func (j *job) askUnsafe(g *vfs.Guard, dir string, check func() error) (bool, error) {
	for {
		// It returns nil or an *UnsafeError, which Accept takes.
		err := check()
		if err == nil {
			return true, nil
		}
		answer := j.onUnsafe
		if answer == nil {
			a, askErr := j.Ask(j.ctx, Question{Kind: Unsafe, Src: dir, Err: err})
			if askErr != nil {
				return false, askErr
			}
			if a.All {
				j.onUnsafe = &a
			}
			answer = &a
		}
		switch {
		case answer.Action != Continue:
			return false, nil
		case answer.All:
			g.AcceptAll()
		default:
			g.Accept(err)
		}
	}
}

var errSkipped = errors.New("skipped")

// skipped turns errSkipped into progress for the entries not copied; other
// errors stop the operation.
func (j *job) skipped(err error, files, bytes int64) error {
	if !errors.Is(err, errSkipped) {
		return err
	}
	j.result.Errors++
	j.progress.FilesDone += files
	j.progress.BytesDone += bytes
	j.report(false)
	return nil
}

// retry runs op, asking what to do when it fails. It returns errSkipped if
// the user skips it.
func (j *job) retry(src, dst string, op func() error) error {
	for {
		if err := j.ctx.Err(); err != nil {
			return err
		}
		err := op()
		if err == nil {
			return nil
		}
		if j.ctx.Err() != nil || errors.Is(err, ErrCancelled) {
			return ErrCancelled
		}
		var fatal *Error
		if errors.As(err, &fatal) {
			return err
		}
		answer := Answer{Action: Skip}
		if j.onError != nil {
			answer = *j.onError
		} else {
			if answer, err = j.Ask(j.ctx, Question{Kind: Failed, Src: src, Dst: dst, Err: err}); err != nil {
				return err
			}
			if answer.All && answer.Action == Skip {
				j.onError = &answer
			}
		}
		if answer.Action != Retry {
			return errSkipped
		}
	}
}

// checkExists asks what to do if dst exists. It returns where to copy, and
// false if the entry is skipped.
func (j *job) checkExists(src, dst string, info fs.FileInfo) (string, bool, error) {
	existing, err := j.Dst.Lstat(dst)
	if err != nil {
		return dst, true, nil
	}
	if existing.IsDir() {
		err := j.retry(src, dst, func() error { return fmt.Errorf("%s is a folder", dst) })
		return "", false, j.skipped(err, 1, sizeOf(info))
	}
	target, ok, err := j.resolveExists(src, dst, info, existing)
	if err == nil && !ok {
		j.result.Skipped++
		j.progress.FilesDone++
		j.progress.BytesDone += sizeOf(info)
		j.report(false)
	}
	return target, ok, err
}

func (j *job) resolveExists(src, dst string, info, existing fs.FileInfo) (string, bool, error) {
	answer := j.onExists
	if answer == nil {
		a, err := j.Ask(j.ctx, Question{Kind: Exists, Src: src, Dst: dst, SrcInfo: info, DstInfo: existing})
		if err != nil {
			return "", false, err
		}
		if a.All {
			j.onExists = &a
		}
		answer = &a
	}
	switch answer.Action {
	case Overwrite:
		return dst, true, nil
	case OverwriteIfNewer:
		return dst, info.ModTime().After(existing.ModTime()), nil
	case Rename:
		if answer.All || answer.NewName == "" {
			return j.freeName(dst), true, nil
		}
		if err := j.Dst.CheckName(answer.NewName); err != nil {
			return "", false, &Error{Code: CodeFailed, Err: err}
		}
		target := j.Dst.Join(j.Dst.Dir(dst), answer.NewName)
		if other, err := j.Dst.Lstat(target); err == nil {
			return j.resolveExists(src, target, info, other)
		}
		return target, true, nil
	default:
		return "", false, nil
	}
}

// freeName returns "name (2).ext", "name (3).ext", ... next to dst.
func (j *job) freeName(dst string) string {
	dir, base := j.Dst.Dir(dst), j.Dst.Base(dst)
	stem, ext := base, ""
	if i := strings.LastIndexByte(base, '.'); i > 0 {
		stem, ext = base[:i], base[i:]
	}
	for n := 2; ; n++ {
		p := j.Dst.Join(dir, fmt.Sprintf("%s (%d)%s", stem, n, ext))
		if _, err := j.Dst.Lstat(p); err != nil {
			return p
		}
	}
}

func sizeOf(info fs.FileInfo) int64 {
	if info.Mode().IsRegular() {
		return info.Size()
	}
	return 0
}

func (j *job) copyLink(src, dst string) error {
	target, err := j.Src.Readlink(src)
	if err != nil {
		return err
	}
	if _, err := j.Dst.Lstat(dst); err == nil {
		if err := j.Dst.Remove(dst); err != nil {
			return err
		}
	}
	return j.Dst.Symlink(target, dst)
}

// copyFile writes to a temporary file next to dst and renames it at the
// end, so dst is never left half-written.
func (j *job) copyFile(src, dst string, info fs.FileInfo) (err error) {
	startDone, startBytes := j.progress.BytesDone, j.result.Bytes
	defer func() {
		if err != nil {
			j.progress.BytesDone, j.result.Bytes = startDone, startBytes
		}
	}()

	suffix := make([]byte, 4)
	rand.Read(suffix)
	tmp := j.Dst.Join(j.Dst.Dir(dst), "."+j.Dst.Base(dst)+".dirhatch-"+hex.EncodeToString(suffix))

	if j.Copier != nil {
		j.progress.OnServer = true
		err := j.Copier.CopyFile(j.ctx, src, tmp, info, j.copied)
		switch {
		case errors.Is(err, errors.ErrUnsupported):
			// The data goes through this computer from now on.
			j.Copier, j.progress.OnServer = nil, false
			j.progress.BytesDone, j.result.Bytes = startDone, startBytes
		case err != nil && j.ctx.Err() != nil:
			return ErrCancelled
		case err != nil:
			return err
		default:
			_ = j.Dst.Chtimes(tmp, info.ModTime())
			if err := j.Dst.Rename(tmp, dst); err != nil {
				_ = j.Dst.Remove(tmp)
				return err
			}
			return nil
		}
	}

	in, err := j.Src.Open(src)
	if err != nil {
		return err
	}
	defer in.Close()

	out, err := j.Dst.Create(tmp, info.Mode().Perm()|0o600)
	if err != nil {
		return err
	}
	closed := false
	defer func() {
		if err != nil {
			if !closed {
				out.Close()
			}
			j.Dst.Remove(tmp)
		}
	}()

	if err := j.stream(out, in); err != nil {
		return err
	}
	// Through the open file: another user who can change the folder could
	// have put a link in its place.
	modeSet := false
	if f, ok := out.(interface{ Chmod(fs.FileMode) error }); ok {
		modeSet = f.Chmod(info.Mode().Perm()) == nil
	}
	closed = true
	if err := out.Close(); err != nil {
		return err
	}
	if !modeSet {
		_ = j.Dst.Chmod(tmp, info.Mode().Perm())
	}
	j.Dst.Chtimes(tmp, info.ModTime())
	return j.Dst.Rename(tmp, dst)
}

// stream copies data, counting progress and honoring pause and cancel.
// Files on a server use their own fast ReadFrom / WriteTo.
func (j *job) stream(out io.Writer, in io.Reader) error {
	_, outRemote := out.(vfs.Remote)
	_, inRemote := in.(vfs.Remote)
	var err error
	switch {
	case outRemote:
		_, err = out.(io.ReaderFrom).ReadFrom(&counter{j: j, r: in})
	case inRemote:
		_, err = in.(io.WriterTo).WriteTo(&counter{j: j, w: out})
	default:
		buf := make([]byte, 1<<20)
		_, err = io.CopyBuffer(&counter{j: j, w: out}, struct{ io.Reader }{in}, buf)
	}
	if err != nil && j.ctx.Err() != nil {
		return ErrCancelled
	}
	return err
}

// counter wraps one side of a copy.
type counter struct {
	j *job
	r io.Reader
	w io.Writer
}

func (c *counter) Read(p []byte) (int, error) {
	if err := c.j.Pause.Wait(c.j.ctx); err != nil {
		return 0, err
	}
	n, err := c.r.Read(p)
	c.add(n)
	return n, err
}

func (c *counter) Write(p []byte) (int, error) {
	if err := c.j.Pause.Wait(c.j.ctx); err != nil {
		return 0, err
	}
	n, err := c.w.Write(p)
	c.add(n)
	return n, err
}

func (c *counter) add(n int) {
	c.j.progress.BytesDone += int64(n)
	c.j.result.Bytes += int64(n)
	c.j.report(false)
}

// copied counts n bytes that the Copier copied, and holds it while paused.
func (j *job) copied(n int64) error {
	j.progress.BytesDone += n
	j.result.Bytes += n
	j.report(false)
	return j.Pause.Wait(j.ctx)
}

func (j *job) report(force bool) {
	if j.Progress == nil {
		return
	}
	now := time.Now()
	if !force && now.Sub(j.last) < ProgressInterval {
		return
	}
	j.last = now
	j.Progress(j.progress)
}

// Gate pauses a running copy. The zero value is not paused.
type Gate struct {
	mu     sync.Mutex
	paused bool
	resume chan struct{}
}

// SetPaused pauses or resumes.
func (g *Gate) SetPaused(paused bool) {
	g.mu.Lock()
	defer g.mu.Unlock()
	if paused == g.paused {
		return
	}
	g.paused = paused
	if paused {
		g.resume = make(chan struct{})
	} else {
		close(g.resume)
	}
}

// Wait returns at once unless paused; then when resumed or ctx ends.
func (g *Gate) Wait(ctx context.Context) error {
	g.mu.Lock()
	paused, resume := g.paused, g.resume
	g.mu.Unlock()
	if !paused {
		return ctx.Err()
	}
	select {
	case <-resume:
		return nil
	case <-ctx.Done():
		return ctx.Err()
	}
}
