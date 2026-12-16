// SPDX-License-Identifier: MPL-2.0

package remote

import (
	"context"
	"errors"
	"io"
	"io/fs"
	"os"
	"path"
	"slices"
	"sync"

	"github.com/pkg/sftp"

	"github.com/DirHatch/dirhatch/core/internal/localfs"
)

// Resolve returns the absolute, cleaned folder for dir joined with child on
// the server. An empty dir means the home folder. Server paths always use /.
func (c *Connection) Resolve(dir, child string) string {
	if dir == "" {
		dir = c.Home
	}
	if !path.IsAbs(dir) {
		dir = path.Join(c.Home, dir)
	}
	return path.Clean(path.Join(dir, child))
}

// HasParent reports whether dir is below the root folder.
func HasParent(dir string) bool {
	return path.Dir(dir) != dir
}

// List reads a folder on the server, with the same contract as
// localfs.List: started once the folder is open, then pages of entries.
func (c *Connection) List(ctx context.Context, dir string, opts localfs.ListOptions,
	started func() error, page func([]localfs.Entry) error) (int, error) {
	info, err := c.sftp.Stat(dir)
	if err != nil {
		return 0, c.classify(err)
	}
	if !info.IsDir() {
		return 0, &localfs.Error{Code: localfs.CodeNotADirectory, Err: errors.New(dir + " is not a folder")}
	}
	if err := started(); err != nil {
		return 0, err
	}

	// SFTP reads a whole folder in one go; the entries are sent in pages
	// like local ones.
	infos, err := c.sftp.ReadDirContext(ctx, dir)
	if err != nil {
		return 0, c.classify(err)
	}
	// Like OpenSSH's sftp, leave out names that no folder can have.
	infos = slices.DeleteFunc(infos, func(info os.FileInfo) bool { return checkName(info.Name()) != nil })
	entries := make([]localfs.Entry, len(infos))
	var links []int
	for i, info := range infos {
		entries[i] = entryFromInfo(info)
		if entries[i].Type == localfs.TypeSymlink {
			links = append(links, i)
		}
	}
	if err := c.resolveLinks(ctx, dir, entries, links); err != nil {
		return 0, err
	}

	total := 0
	size := opts.FirstPageSize
	for len(entries) > 0 {
		if ctx.Err() != nil {
			return total, &localfs.Error{Code: localfs.CodeCancelled, Err: ctx.Err()}
		}
		n := min(size, len(entries))
		if err := page(entries[:n]); err != nil {
			return total, err
		}
		total += n
		entries = entries[n:]
		size = opts.PageSize
	}
	return total, nil
}

// resolveLinks finds out what symlinks point to, a few at a time.
func (c *Connection) resolveLinks(ctx context.Context, dir string, entries []localfs.Entry, links []int) error {
	work := make(chan int)
	var wg sync.WaitGroup
	for range min(8, len(links)) {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for i := range work {
				if target, err := c.sftp.Stat(path.Join(dir, entries[i].Name)); err == nil {
					entries[i].TargetType = typeOf(target.Mode())
				}
			}
		}()
	}
	var err error
	for _, i := range links {
		if ctx.Err() != nil {
			err = &localfs.Error{Code: localfs.CodeCancelled, Err: ctx.Err()}
			break
		}
		work <- i
	}
	close(work)
	wg.Wait()
	return err
}

func entryFromInfo(info os.FileInfo) localfs.Entry {
	e := localfs.Entry{
		Name:        info.Name(),
		Type:        typeOf(info.Mode()),
		Size:        info.Size(),
		ModUnixMs:   info.ModTime().UnixMilli(),
		Permissions: uint32(info.Mode().Perm()),
	}
	if e.Type == localfs.TypeDirectory {
		e.Size = 0
	}
	return e
}

func typeOf(mode fs.FileMode) localfs.EntryType {
	switch {
	case mode.IsRegular():
		return localfs.TypeFile
	case mode.IsDir():
		return localfs.TypeDirectory
	case mode&fs.ModeSymlink != 0:
		return localfs.TypeSymlink
	default:
		return localfs.TypeOther
	}
}

func (c *Connection) classify(err error) error {
	switch {
	case c.Lost(), errors.Is(err, sftp.ErrSSHFxConnectionLost), errors.Is(err, io.EOF):
		return &Error{Code: CodeConnectionLost, Err: err}
	case errors.Is(err, fs.ErrNotExist):
		return &localfs.Error{Code: localfs.CodeNotFound, Err: err}
	case errors.Is(err, fs.ErrPermission):
		return &localfs.Error{Code: localfs.CodePermissionDenied, Err: err}
	default:
		return &localfs.Error{Code: localfs.CodeIO, Err: err}
	}
}
