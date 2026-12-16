// SPDX-License-Identifier: MPL-2.0

// Package vfs is what file operations need from a location: the local disk
// or a server over SFTP.
package vfs

import (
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

	Stat(path string) (fs.FileInfo, error)
	// Lstat does not follow a symbolic link at the end of path.
	Lstat(path string) (fs.FileInfo, error)
	// ReadDir returns the folder's entries without following links.
	ReadDir(path string) ([]fs.FileInfo, error)

	Open(path string) (io.ReadCloser, error)
	// Create makes a new file; it fails if path exists.
	Create(path string, perm fs.FileMode) (io.WriteCloser, error)
	// OpenWrite opens an existing file for writing and empties it.
	OpenWrite(path string) (io.WriteCloser, error)
	Mkdir(path string, perm fs.FileMode) error
	Readlink(path string) (string, error)
	Symlink(target, path string) error
	Chmod(path string, mode fs.FileMode) error
	Chtimes(path string, mtime time.Time) error
	// Rename replaces newpath if it is a file.
	Rename(oldpath, newpath string) error
	// Remove removes a file, a link, or an empty folder.
	Remove(path string) error
}

// Remote is implemented by files on a server. Copying uses their
// ReadFrom and WriteTo, which keep many requests in flight.
type Remote interface {
	Remote()
}
