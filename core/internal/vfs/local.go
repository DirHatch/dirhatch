// SPDX-License-Identifier: MPL-2.0

package vfs

import (
	"io"
	"io/fs"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"time"
)

// Local is the local disk.
type Local struct{}

func (Local) Join(elem ...string) string { return filepath.Join(elem...) }
func (Local) Dir(path string) string     { return filepath.Dir(path) }
func (Local) Base(path string) string    { return filepath.Base(path) }

// CheckName also refuses the names that Windows reads as something else: a
// path ("..\\x", "C:x"), a device ("NUL"), or the name without the dots and
// spaces at its end.
func (Local) CheckName(name string) error {
	for i := range len(name) {
		if os.IsPathSeparator(name[i]) || name[i] == 0 {
			return &NameError{name}
		}
	}
	if name == "." || !filepath.IsLocal(name) ||
		runtime.GOOS == "windows" && strings.TrimRight(name, ". ") != name {
		return &NameError{name}
	}
	return nil
}

func (Local) Stat(path string) (fs.FileInfo, error)  { return os.Stat(path) }
func (Local) Lstat(path string) (fs.FileInfo, error) { return os.Lstat(path) }

func (Local) ReadDir(path string) ([]fs.FileInfo, error) {
	entries, err := os.ReadDir(path)
	if err != nil {
		return nil, err
	}
	infos := make([]fs.FileInfo, 0, len(entries))
	for _, e := range entries {
		info, err := e.Info()
		if err != nil {
			if os.IsNotExist(err) {
				continue // removed meanwhile
			}
			return nil, err
		}
		infos = append(infos, info)
	}
	return infos, nil
}

func (Local) Open(path string) (io.ReadCloser, error) { return os.Open(path) }

func (Local) Create(path string, perm fs.FileMode) (io.WriteCloser, error) {
	return os.OpenFile(path, os.O_WRONLY|os.O_CREATE|os.O_EXCL, perm)
}

func (Local) OpenWrite(path string) (io.WriteCloser, error) {
	return os.OpenFile(path, os.O_WRONLY|os.O_TRUNC, 0)
}

func (Local) Mkdir(path string, perm fs.FileMode) error  { return os.Mkdir(path, perm) }
func (Local) Readlink(path string) (string, error)       { return os.Readlink(path) }
func (Local) Symlink(target, path string) error          { return os.Symlink(target, path) }
func (Local) Chmod(path string, mode fs.FileMode) error  { return os.Chmod(path, mode) }
func (Local) Chtimes(path string, mtime time.Time) error { return os.Chtimes(path, mtime, mtime) }
func (Local) Rename(oldpath, newpath string) error       { return os.Rename(oldpath, newpath) }
func (Local) Remove(path string) error                   { return os.Remove(path) }
