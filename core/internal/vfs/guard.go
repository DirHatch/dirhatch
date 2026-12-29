// SPDX-License-Identifier: MPL-2.0

package vfs

import (
	"errors"
	"fmt"
	"io/fs"
	"slices"
)

// Guard finds folders that users other than the trusted ones can change.
// A root panel works over SFTP, which names every file by its full path: a
// user who can rename an entry on the way could swap a folder for a link
// while an operation runs, and make root change files elsewhere.
type Guard struct {
	fsys     FS
	trusted  []uint32
	groups   []uint32
	checked  map[string]error
	accepted map[string]bool
	// Folders whose entries may be replaced (Accept after CheckEntry).
	acceptedEntries map[string]bool
	// The folder of the last CheckEntry.
	entryDir     string
	entryDirInfo fs.FileInfo
	all          bool
}

// NewGuard returns a guard for fsys that trusts the users trusted, for
// example root and the user who started the root shell.
func NewGuard(fsys FS, trusted ...uint32) *Guard {
	return &Guard{fsys: fsys, trusted: trusted, checked: map[string]error{},
		accepted: map[string]bool{}, acceptedEntries: map[string]bool{}}
}

// TrustGroups also trusts the groups gids: groups that only trusted users
// can be in, such as the user's own private group.
func (g *Guard) TrustGroups(gids ...uint32) {
	g.groups = append(g.groups, gids...)
	clear(g.checked)
}

// UnsafeError says who else can change a folder.
type UnsafeError struct {
	Path string
	// Who: "user 1001", "group 20", "other users", or "unknown users".
	Who string
	// Err is set if the folder could not be checked.
	Err error
	// entries: from CheckEntry, about the entries of Path.
	entries bool
}

func (e *UnsafeError) Error() string {
	if e.Err != nil {
		return fmt.Sprintf("cannot check who can change %s: %v", e.Path, e.Err)
	}
	return fmt.Sprintf("%s can change %s", e.Who, e.Path)
}

func (e *UnsafeError) Unwrap() error { return e.Err }

// RealPather is a file system that resolves the links in a path.
type RealPather interface {
	RealPath(path string) (string, error)
}

// Check returns an *UnsafeError unless only trusted users can make dir name
// another folder: change dir or a folder above it, or a link on the way.
// Then creating, removing, and renaming entries in dir is safe, as long as
// a link at the end of a path is not followed.
func (g *Guard) Check(dir string) error {
	if g.all {
		return nil
	}
	if err, ok := g.checked[dir]; ok {
		return err
	}
	err := g.check(dir)
	g.checked[dir] = err
	return err
}

// CheckEntry returns an *UnsafeError unless only trusted users can replace
// entry (from Lstat) in the folder dir, or make dir another folder. Changing
// the mode or owner over SFTP needs this: it follows a link at the end of a
// path, so nobody may put one in the entry's place. If the entry changes again
// after it got a new owner, that is newOwner (else nil): in a sticky folder,
// the owner can replace it.
func (g *Guard) CheckEntry(dir string, entry fs.FileInfo, newOwner *uint32) error {
	if g.all {
		return nil
	}
	if err := g.Check(dir); err != nil {
		return err
	}
	// Whoever can make dir another folder can replace its entries too, so one
	// answer is enough for both.
	if g.acceptedEntries[dir] || g.accepted[dir] {
		return nil
	}
	if g.entryDirInfo == nil || g.entryDir != dir {
		info, err := g.fsys.Stat(dir)
		if err != nil {
			return &UnsafeError{Path: dir, Err: err, entries: true}
		}
		g.entryDir, g.entryDirInfo = dir, info
	}
	if newOwner != nil && !slices.Contains(g.trusted, *newOwner) {
		entry = nil // like an entry that anybody may make
	}
	if who := g.changer(g.entryDirInfo, entry); who != "" {
		return &UnsafeError{Path: dir, Who: who, entries: true}
	}
	return nil
}

// Accept treats the folder of err (from Check or CheckEntry) as safe, so
// that the check goes on to what is in it.
func (g *Guard) Accept(err error) {
	var unsafe *UnsafeError
	if errors.As(err, &unsafe) {
		if unsafe.entries {
			g.acceptedEntries[unsafe.Path] = true
			return
		}
		g.accepted[unsafe.Path] = true
		clear(g.checked)
	}
}

// AcceptAll turns the guard off.
func (g *Guard) AcceptAll() { g.all = true }

func (g *Guard) check(p string) error {
	parent := g.fsys.Dir(p)
	if parent == p {
		return nil
	}
	if err := g.Check(parent); err != nil {
		return err
	}
	if g.accepted[p] {
		return nil
	}
	parentInfo, err := g.fsys.Stat(parent)
	if err != nil {
		return &UnsafeError{Path: p, Err: err}
	}
	info, err := g.fsys.Lstat(p)
	switch {
	case errors.Is(err, fs.ErrNotExist):
		// Whoever can add entries to the parent can make it.
		info = nil
	case err != nil:
		return &UnsafeError{Path: p, Err: err}
	}
	if who := g.changer(parentInfo, info); who != "" {
		return &UnsafeError{Path: p, Who: who}
	}
	if info == nil || info.Mode()&fs.ModeSymlink == 0 {
		return nil
	}
	// The link cannot change; the folders on the way to its target must not
	// either.
	resolver, ok := g.fsys.(RealPather)
	if !ok {
		return &UnsafeError{Path: p, Err: errors.New("links cannot be resolved here")}
	}
	target, err := resolver.RealPath(p)
	if err != nil {
		return &UnsafeError{Path: p, Err: err}
	}
	return g.Check(target)
}

// changer returns who, apart from the trusted users, can replace entry (nil:
// an entry that does not exist yet) in the folder parent, or "".
func (g *Guard) changer(parent, entry fs.FileInfo) string {
	uid, gid, ok := Owner(parent)
	if !ok {
		return "unknown users"
	}
	if !slices.Contains(g.trusted, uid) {
		return fmt.Sprintf("user %d", uid)
	}
	perm := parent.Mode().Perm()
	if perm&0o022 == 0 {
		return ""
	}
	// In a sticky folder (like /tmp), only an entry's owner can rename it.
	if parent.Mode()&fs.ModeSticky != 0 && entry != nil {
		if owner, _, ok := Owner(entry); ok && slices.Contains(g.trusted, owner) {
			return ""
		}
	}
	if perm&0o002 != 0 {
		return "other users"
	}
	if slices.Contains(g.groups, gid) {
		return ""
	}
	return fmt.Sprintf("group %d", gid)
}
