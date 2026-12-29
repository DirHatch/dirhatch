// SPDX-License-Identifier: MPL-2.0

// Package vfs is what file operations need from a location: the local disk
// or a server over SFTP.
package vfs

import (
	"context"
	"fmt"
	"io"
	"io/fs"
	"time"
)

// FS is a file system. Paths are absolute and use the file system's own
// separator (Join, Dir, and Base handle them).
type FS interface {
	Join(elem ...string) string
	Dir(path string) string
	Base(path string) string
	// CheckName returns an error unless name is one plain entry of a folder
	// here, so that joining it to a folder stays inside that folder. Check
	// names that come from another place (a server may send any name)
	// before using them.
	CheckName(name string) error

	Stat(path string) (fs.FileInfo, error)
	// Lstat does not follow a symbolic link at the end of path.
	Lstat(path string) (fs.FileInfo, error)
	// ReadDir returns the folder's entries without following links.
	ReadDir(path string) ([]fs.FileInfo, error)

	Open(path string) (io.ReadCloser, error)
	// Create makes a new file; it fails if path exists.
	Create(path string, perm fs.FileMode) (io.WriteCloser, error)
	// OpenWrite opens an existing file for writing. It does not empty it,
	// and does not follow a link at the end of path where the file system
	// can (the local disk, except on Windows).
	OpenWrite(path string) (io.WriteCloser, error)
	Mkdir(path string, perm fs.FileMode) error
	Readlink(path string) (string, error)
	Symlink(target, path string) error
	Chmod(path string, mode fs.FileMode) error
	// Lchown changes the owner and group of path. It does not follow a link
	// at the end of path: it changes the link itself, or returns
	// errors.ErrUnsupported where that is not possible (on servers).
	Lchown(path string, uid, gid uint32) error
	Chtimes(path string, mtime time.Time) error
	// Rename replaces newpath if it is a file.
	Rename(oldpath, newpath string) error
	// Remove removes a file, a link, or an empty folder.
	Remove(path string) error
}

// NameError is returned by CheckName.
type NameError struct{ Name string }

func (e *NameError) Error() string {
	return fmt.Sprintf("%q cannot be used as a file name here", e.Name)
}

// Remote is implemented by files on a server. Copying uses their
// ReadFrom and WriteTo, which keep many requests in flight.
type Remote interface {
	Remote()
}

// Copier copies files where they are, so that the data does not pass
// through this computer (on a server, when both sides of a copy are there).
type Copier interface {
	// CopyFile makes the new file dst (it fails if dst exists) with the
	// contents of src and the mode info.Mode().Perm(); info is src's Lstat.
	// It calls progress with the bytes copied since the last call, and
	// stops with progress's error. If it fails, dst does not exist.
	// errors.ErrUnsupported: it cannot copy here; copy the data another way.
	CopyFile(ctx context.Context, src, dst string, info fs.FileInfo, progress func(n int64) error) error
}
