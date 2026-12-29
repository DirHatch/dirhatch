// SPDX-License-Identifier: MPL-2.0

//go:build unix

package vfs

import (
	"errors"
	"io"
	"io/fs"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"time"
)

// Tree is the local disk for one copy or delete. Below the folders the job
// starts in (its anchors, which the user chose), it never resolves a path
// again: it opens each folder from the one above it, checks that it is the
// folder it saw (not a link), and works on entries through the open folder.
// So another user who can change a folder on the way cannot swap it for a
// link while the job runs, and make it delete or overwrite other files.
type Tree struct {
	Local
	anchors []string
	roots   map[string]*os.Root
	// open holds the folders below an anchor that the last path needed.
	open map[string]*os.Root
}

// errReplaced: a folder on the way is not the one that was there.
var errReplaced = errors.New("it was replaced, perhaps by a link")

// NewTree returns the local disk for a job that starts in anchors; close
// releases the open folders when the job is done.
func NewTree(anchors ...string) (fsys FS, close func()) {
	t := &Tree{roots: map[string]*os.Root{}, open: map[string]*os.Root{}}
	for _, a := range anchors {
		t.anchors = append(t.anchors, filepath.Clean(a))
	}
	return t, t.close
}

func (t *Tree) close() {
	for _, r := range t.open {
		_ = r.Close()
	}
	for _, r := range t.roots {
		_ = r.Close()
	}
	clear(t.open)
	clear(t.roots)
}

// anchor returns the longest anchor that p is below, or "".
func (t *Tree) anchor(p string) string {
	best := ""
	for _, a := range t.anchors {
		if len(a) > len(best) && len(p) > len(a) && strings.HasPrefix(p, a) &&
			(p[len(a)] == '/' || a == "/") {
			best = a
		}
	}
	return best
}

// anchorRoot opens the anchor a, once.
func (t *Tree) anchorRoot(a string) (*os.Root, error) {
	if r := t.roots[a]; r != nil {
		return r, nil
	}
	r, err := os.OpenRoot(a)
	if err != nil {
		return nil, err
	}
	t.roots[a] = r
	return r, nil
}

// parent returns the open folder that holds p, and p's name in it. ok is
// false if p is not below an anchor: then the path is used as it is.
func (t *Tree) parent(p string) (dir *os.Root, name string, ok bool, err error) {
	p = filepath.Clean(p)
	a := t.anchor(p)
	if a == "" {
		return nil, "", false, nil
	}
	if dir, err = t.anchorRoot(a); err != nil {
		return nil, "", true, err
	}
	parts := strings.Split(strings.TrimPrefix(p[len(a):], "/"), "/")
	needed := map[string]bool{}
	path := a
	for _, part := range parts[:len(parts)-1] {
		path = filepath.Join(path, part)
		needed[path] = true
		if dir, err = t.child(dir, path, part); err != nil {
			break
		}
	}
	// Only the folders on the way stay open.
	for path, r := range t.open {
		if !needed[path] {
			_ = r.Close()
			delete(t.open, path)
		}
	}
	if err != nil {
		return nil, "", true, err
	}
	return dir, parts[len(parts)-1], true, nil
}

// child opens the folder name in dir, at path.
func (t *Tree) child(dir *os.Root, path, name string) (*os.Root, error) {
	if r := t.open[path]; r != nil {
		return r, nil
	}
	before, err := dir.Lstat(name)
	if err != nil {
		return nil, err
	}
	if !before.IsDir() {
		return nil, &fs.PathError{Op: "open", Path: path, Err: errReplaced}
	}
	// OpenRoot would follow a link that leads to another folder in dir.
	r, err := dir.OpenRoot(name)
	if err != nil {
		return nil, err
	}
	after, err := r.Stat(".")
	if err == nil && !os.SameFile(before, after) {
		err = &fs.PathError{Op: "open", Path: path, Err: errReplaced}
	}
	if err != nil { // for example a folder that can be read but not entered
		_ = r.Close()
		return nil, err
	}
	t.open[path] = r
	return r, nil
}

// folder returns the folder p itself, open; ok is false if p is not an
// anchor or below one.
func (t *Tree) folder(p string) (*os.Root, bool, error) {
	p = filepath.Clean(p)
	if slices.Contains(t.anchors, p) {
		r, err := t.anchorRoot(p)
		return r, true, err
	}
	if r := t.open[p]; r != nil {
		return r, true, nil
	}
	dir, name, ok, err := t.parent(p)
	if !ok || err != nil {
		return nil, ok, err
	}
	r, err := t.child(dir, p, name)
	return r, true, err
}

func (t *Tree) Stat(p string) (fs.FileInfo, error) {
	dir, name, ok, err := t.parent(p)
	if !ok {
		return t.Local.Stat(p)
	}
	if err != nil {
		return nil, err
	}
	return dir.Stat(name)
}

func (t *Tree) Lstat(p string) (fs.FileInfo, error) {
	dir, name, ok, err := t.parent(p)
	if !ok {
		return t.Local.Lstat(p)
	}
	if err != nil {
		return nil, err
	}
	return dir.Lstat(name)
}

func (t *Tree) ReadDir(p string) ([]fs.FileInfo, error) {
	r, ok, err := t.folder(p)
	if !ok {
		return t.Local.ReadDir(p)
	}
	if err != nil {
		return nil, err
	}
	f, err := r.Open(".")
	if err != nil {
		return nil, err
	}
	defer func() { _ = f.Close() }()
	entries, err := f.ReadDir(-1)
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

func (t *Tree) Open(p string) (io.ReadCloser, error) {
	dir, name, ok, err := t.parent(p)
	if !ok {
		return t.Local.Open(p)
	}
	if err != nil {
		return nil, err
	}
	before, err := dir.Lstat(name)
	if err != nil {
		return nil, err
	}
	f, err := dir.Open(name)
	if err != nil {
		return nil, err
	}
	// Not a link put there meanwhile, to another file.
	if after, err := f.Stat(); err != nil || !os.SameFile(before, after) {
		_ = f.Close()
		return nil, &fs.PathError{Op: "open", Path: p, Err: errReplaced}
	}
	return f, nil
}

func (t *Tree) Create(p string, perm fs.FileMode) (io.WriteCloser, error) {
	dir, name, ok, err := t.parent(p)
	if !ok {
		return t.Local.Create(p, perm)
	}
	if err != nil {
		return nil, err
	}
	return dir.OpenFile(name, os.O_WRONLY|os.O_CREATE|os.O_EXCL, perm)
}

func (t *Tree) OpenWrite(p string) (io.WriteCloser, error) {
	dir, name, ok, err := t.parent(p)
	if !ok {
		return t.Local.OpenWrite(p)
	}
	if err != nil {
		return nil, err
	}
	return dir.OpenFile(name, os.O_WRONLY, 0)
}

func (t *Tree) Mkdir(p string, perm fs.FileMode) error {
	dir, name, ok, err := t.parent(p)
	if !ok {
		return t.Local.Mkdir(p, perm)
	}
	if err != nil {
		return err
	}
	return dir.Mkdir(name, perm)
}

func (t *Tree) Readlink(p string) (string, error) {
	dir, name, ok, err := t.parent(p)
	if !ok {
		return t.Local.Readlink(p)
	}
	if err != nil {
		return "", err
	}
	return dir.Readlink(name)
}

func (t *Tree) Symlink(target, p string) error {
	dir, name, ok, err := t.parent(p)
	if !ok {
		return t.Local.Symlink(target, p)
	}
	if err != nil {
		return err
	}
	return dir.Symlink(target, name)
}

// Chmod and Chtimes change a folder through its open folder, so a link put
// in its place is not followed.
func (t *Tree) Chmod(p string, mode fs.FileMode) error {
	dir, name, ok, err := t.parent(p)
	if !ok {
		return t.Local.Chmod(p, mode)
	}
	if err != nil {
		return err
	}
	if info, err := dir.Lstat(name); err == nil && info.IsDir() {
		r, _, err := t.folder(p)
		if errors.Is(err, fs.ErrPermission) {
			// It cannot be opened: this may be to change that. A link put in
			// its place can only lead to another entry of dir.
			return dir.Chmod(name, mode)
		}
		if err != nil {
			return err
		}
		return r.Chmod(".", mode)
	}
	return dir.Chmod(name, mode)
}

func (t *Tree) Lchown(p string, uid, gid uint32) error {
	dir, name, ok, err := t.parent(p)
	if !ok {
		return t.Local.Lchown(p, uid, gid)
	}
	if err != nil {
		return err
	}
	return dir.Lchown(name, int(uid), int(gid))
}

func (t *Tree) Chtimes(p string, mtime time.Time) error {
	dir, name, ok, err := t.parent(p)
	if !ok {
		return t.Local.Chtimes(p, mtime)
	}
	if err != nil {
		return err
	}
	if info, err := dir.Lstat(name); err == nil && info.IsDir() {
		r, _, err := t.folder(p)
		if err != nil {
			return err
		}
		return r.Chtimes(".", mtime, mtime)
	}
	return dir.Chtimes(name, mtime, mtime)
}

func (t *Tree) Rename(oldpath, newpath string) error {
	oldDir, oldName, oldOK, err := t.parent(oldpath)
	if oldOK && err == nil && filepath.Dir(filepath.Clean(oldpath)) == filepath.Dir(filepath.Clean(newpath)) {
		return oldDir.Rename(oldName, filepath.Base(newpath))
	}
	if oldOK && err != nil {
		return err
	}
	// Into another folder: only entries of the anchors move that way.
	return t.Local.Rename(oldpath, newpath)
}

func (t *Tree) Remove(p string) error {
	dir, name, ok, err := t.parent(p)
	if !ok {
		return t.Local.Remove(p)
	}
	if err != nil {
		return err
	}
	return dir.Remove(name)
}
