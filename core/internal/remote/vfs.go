// SPDX-License-Identifier: MPL-2.0

package remote

import (
	"crypto/rand"
	"encoding/hex"
	"errors"
	"io"
	"io/fs"
	"os"
	"path"
	"strings"
	"time"

	"github.com/pkg/sftp"

	"github.com/DirHatch/dirhatch/core/internal/vfs"
)

// FS returns the server's files for file operations.
func (c *Connection) FS() vfs.FS { return sftpFS{c} }

type sftpFS struct{ c *Connection }

var _ vfs.FS = sftpFS{}

func (sftpFS) Join(elem ...string) string { return path.Join(elem...) }
func (sftpFS) Dir(p string) string        { return path.Dir(p) }
func (sftpFS) Base(p string) string       { return path.Base(p) }

func (sftpFS) CheckName(name string) error { return checkName(name) }

// checkName refuses names that are not one plain entry of a folder on a
// server. A server can send ".." or "/": the SFTP package leaves out a plain
// "..", but turns "x/.." into "..".
func checkName(name string) error {
	if name == "" || name == "." || name == ".." || strings.ContainsAny(name, "/\x00") {
		return &vfs.NameError{Name: name}
	}
	return nil
}

func (f sftpFS) Stat(p string) (fs.FileInfo, error)  { return f.c.sftp.Stat(p) }
func (f sftpFS) Lstat(p string) (fs.FileInfo, error) { return f.c.sftp.Lstat(p) }

func (f sftpFS) ReadDir(p string) ([]fs.FileInfo, error) { return f.c.sftp.ReadDir(p) }

func (f sftpFS) Open(p string) (io.ReadCloser, error) {
	file, err := f.c.sftp.Open(p)
	if err != nil {
		return nil, err
	}
	return remoteReader{file}, nil
}

func (f sftpFS) Create(p string, perm fs.FileMode) (io.WriteCloser, error) {
	file, err := f.c.sftp.OpenFile(p, os.O_WRONLY|os.O_CREATE|os.O_EXCL)
	if err != nil {
		return nil, err
	}
	// SFTP creates the file with the server's umask (often 0644); its mode
	// can only be set a moment later. If that lets more users open it than
	// perm, someone may have opened it already and could read (or write)
	// what follows. Then the file is written in a private folder instead.
	// The mode is set again after copying.
	if info, err := file.Stat(); err != nil || info.Mode().Perm()&^perm != 0 {
		_ = file.Close()
		_ = f.c.sftp.Remove(p)
		return f.createPrivately(p, perm)
	}
	return remoteWriter{file}, nil
}

// createPrivately writes the new file p in a new folder next to it that
// only the user can enter, and moves it to p when it is closed.
func (f sftpFS) createPrivately(p string, perm fs.FileMode) (io.WriteCloser, error) {
	suffix := make([]byte, 6)
	rand.Read(suffix)
	dir := path.Join(path.Dir(p), ".dirhatch-"+hex.EncodeToString(suffix))
	if err := f.c.sftp.Mkdir(dir); err != nil {
		return nil, err
	}
	// Nobody can open a file in the folder once it is 0700, also through a
	// handle of the folder opened before.
	if err := f.c.sftp.Chmod(dir, 0o700); err != nil {
		_ = f.c.sftp.RemoveDirectory(dir)
		return nil, err
	}
	tmp := path.Join(dir, path.Base(p))
	file, err := f.c.sftp.OpenFile(tmp, os.O_WRONLY|os.O_CREATE|os.O_EXCL)
	if err == nil {
		if err = file.Chmod(perm); err != nil {
			_ = file.Close()
			_ = f.c.sftp.Remove(tmp)
		}
	}
	if err != nil {
		_ = f.c.sftp.RemoveDirectory(dir)
		return nil, err
	}
	return &privateWriter{remoteWriter: remoteWriter{file}, c: f.c, tmp: tmp, target: p, dir: dir}, nil
}

// privateWriter is a file written by createPrivately.
type privateWriter struct {
	remoteWriter
	c                *Connection
	tmp, target, dir string
}

func (w *privateWriter) Close() error {
	err := w.remoteWriter.Close()
	if err == nil {
		// Like Create, this fails if target exists.
		err = w.c.sftp.Rename(w.tmp, w.target)
	}
	if err != nil {
		_ = w.c.sftp.Remove(w.tmp)
	}
	_ = w.c.sftp.RemoveDirectory(w.dir)
	return err
}

func (f sftpFS) OpenWrite(p string) (io.WriteCloser, error) {
	file, err := f.c.sftp.OpenFile(p, os.O_WRONLY)
	if err != nil {
		return nil, err
	}
	return remoteWriter{file}, nil
}

func (f sftpFS) Mkdir(p string, perm fs.FileMode) error {
	if err := f.c.sftp.Mkdir(p); err != nil {
		return err
	}
	return f.c.sftp.Chmod(p, perm)
}

func (f sftpFS) Readlink(p string) (string, error)       { return f.c.sftp.ReadLink(p) }
func (f sftpFS) RealPath(p string) (string, error)       { return f.c.sftp.RealPath(p) }
func (f sftpFS) Symlink(target, p string) error          { return f.c.sftp.Symlink(target, p) }
func (f sftpFS) Chmod(p string, mode fs.FileMode) error  { return f.c.sftp.Chmod(p, mode) }
func (f sftpFS) Chtimes(p string, mtime time.Time) error { return f.c.sftp.Chtimes(p, mtime, mtime) }
func (f sftpFS) Remove(p string) error                   { return f.c.sftp.Remove(p) }

// Lchown refuses links: SFTP would change the file they point to.
func (f sftpFS) Lchown(p string, uid, gid uint32) error {
	info, err := f.c.sftp.Lstat(p)
	if err != nil {
		return err
	}
	if info.Mode()&fs.ModeSymlink != 0 {
		return &fs.PathError{Op: "chown", Path: p, Err: errors.ErrUnsupported}
	}
	return f.c.sftp.Chown(p, int(uid), int(gid))
}

func (f sftpFS) Rename(oldpath, newpath string) error {
	err := f.c.sftp.PosixRename(oldpath, newpath)
	var status *sftp.StatusError
	if err == nil || !errors.As(err, &status) || status.FxCode() != sftp.ErrSSHFxOpUnsupported {
		return err
	}
	// Without posix-rename, a plain rename fails if newpath exists.
	if info, statErr := f.c.sftp.Lstat(newpath); statErr == nil && !info.IsDir() {
		if err := f.c.sftp.Remove(newpath); err != nil {
			return err
		}
	}
	return f.c.sftp.Rename(oldpath, newpath)
}

// remoteReader and remoteWriter keep the fast WriteTo and ReadFrom of SFTP
// files (many requests in flight).
type remoteReader struct{ *sftp.File }

func (remoteReader) Remote() {}

type remoteWriter struct{ *sftp.File }

func (remoteWriter) Remote() {}

func (w remoteWriter) ReadFrom(r io.Reader) (int64, error) {
	return w.File.ReadFromWithConcurrency(r, 0)
}
