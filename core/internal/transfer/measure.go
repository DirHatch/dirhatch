// SPDX-License-Identifier: MPL-2.0

package transfer

import (
	"context"
	"errors"
	"io/fs"
	"time"

	"github.com/DirHatch/dirhatch/core/internal/vfs"
)

// Measured counts entries and everything in them.
type Measured struct {
	// Files counts everything that is not a folder.
	Files   int64
	Folders int64
	// Bytes is the size of the regular files.
	Bytes int64
	// Unreadable counts folders that could not be read.
	Unreadable int64
}

// Measure counts names in dir and everything below them, without following
// links. It calls progress with the numbers so far, at most every
// ProgressInterval.
func Measure(ctx context.Context, fsys vfs.FS, dir string, names []string,
	progress func(Measured)) (Measured, error) {
	var m Measured
	infos, err := Lstats(ctx, fsys, dir, names)
	if err != nil {
		return m, err
	}
	last := time.Now()
	for _, name := range names {
		info := infos[name]
		if info == nil {
			continue
		}
		err := walk(ctx, fsys, fsys.Join(dir, name), info, func(info fs.FileInfo) {
			switch {
			case info.IsDir():
				m.Folders++
			case info.Mode().IsRegular():
				m.Bytes += info.Size()
				fallthrough
			default:
				m.Files++
			}
			if now := time.Now(); now.Sub(last) >= ProgressInterval {
				last = now
				progress(m)
			}
		}, func() { m.Unreadable++ })
		if err != nil {
			return m, err
		}
	}
	return m, nil
}

// walk calls visit for the entry p (with info from Lstat) and everything
// below it, and unreadable for each folder that cannot be read. It only
// stops when ctx ends. Names that cannot be used are left out.
func walk(ctx context.Context, fsys vfs.FS, p string, info fs.FileInfo, visit func(fs.FileInfo),
	unreadable func()) error {
	if err := ctx.Err(); err != nil {
		return err
	}
	visit(info)
	if !info.IsDir() {
		return nil
	}
	entries, err := fsys.ReadDir(p)
	if err != nil {
		unreadable()
		return nil
	}
	for _, e := range entries {
		if fsys.CheckName(e.Name()) != nil {
			continue
		}
		if err := walk(ctx, fsys, fsys.Join(p, e.Name()), e, visit, unreadable); err != nil {
			return err
		}
	}
	return nil
}

// manyNames is from how many names on reading the whole folder is better
// than asking for each entry (a round trip each on a server).
const manyNames = 16

// Lstats returns the Lstat of names in dir. Missing entries are left out;
// another error is returned.
func Lstats(ctx context.Context, fsys vfs.FS, dir string, names []string) (map[string]fs.FileInfo, error) {
	for _, name := range names {
		if err := fsys.CheckName(name); err != nil {
			return nil, &Error{Code: CodeInvalidName, Err: err}
		}
	}
	infos := make(map[string]fs.FileInfo, len(names))
	if len(names) >= manyNames {
		if entries, err := fsys.ReadDir(dir); err == nil {
			wanted := make(map[string]bool, len(names))
			for _, name := range names {
				wanted[name] = true
			}
			for _, e := range entries {
				if wanted[e.Name()] {
					infos[e.Name()] = e
				}
			}
			return infos, nil
		}
	}
	for _, name := range names {
		if err := ctx.Err(); err != nil {
			return nil, err
		}
		info, err := fsys.Lstat(fsys.Join(dir, name))
		if errors.Is(err, fs.ErrNotExist) {
			continue
		}
		if err != nil {
			return nil, err
		}
		infos[name] = info
	}
	return infos, nil
}
