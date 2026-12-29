// SPDX-License-Identifier: MPL-2.0

package transfer

import (
	"context"
	"errors"
	"fmt"
	"io/fs"

	"github.com/DirHatch/dirhatch/core/internal/vfs"
)

// Attributes are changes to the permissions and owner of entries.
type Attributes struct {
	// Only the bits in ModeMask change, to those in Mode (vfs.UnixMode).
	ModeMask, Mode uint32
	// UID and GID are the new owner and group, or nil to keep them.
	UID, GID *uint32
	// Recursive also changes everything in the folders.
	Recursive bool
	// ExecuteIfAny adds execute bits only to folders, and to files that
	// somebody can execute already, like X in chmod.
	ExecuteIfAny bool
}

const (
	executeBits = 0o111
	// enterBits let a folder's owner read it and enter it.
	enterBits = 0o500
)

// mode returns the permissions that an entry of mode m gets.
func (a *Attributes) mode(m fs.FileMode) uint32 {
	have := vfs.UnixMode(m)
	want := have&^a.ModeMask | a.Mode&a.ModeMask
	if a.ExecuteIfAny && !m.IsDir() && have&executeBits == 0 {
		want &^= executeBits
	}
	return want
}

// changer is a job that changes attributes.
type changer struct {
	*job
	Attributes
	// skipDirs are the folders the user skipped because others can change
	// them.
	skipDirs map[string]bool
}

var (
	errNoAttributes = errors.New("this file system has no Unix permissions and owners")
	errBecameLink   = errors.New("it was replaced by a link")
)

// Change changes the attributes of Names in SrcDir on Src. Links are never
// followed: only their owner changes, where that is possible. Failed entries
// are asked about like when copying. Result.Files counts the entries that
// are as wanted now, Result.Skipped the links left as they are.
func Change(ctx context.Context, opts Options, attributes Attributes) (Result, error) {
	c := &changer{job: newJob(ctx, opts), Attributes: attributes, skipDirs: map[string]bool{}}
	return c.finish(c.run())
}

func (c *changer) run() error {
	infos, err := Lstats(c.ctx, c.Src, c.SrcDir, c.Names)
	if err != nil {
		return err
	}
	c.progress.Scanning = true
	c.report(true)
	count := func(fs.FileInfo) {
		c.progress.FilesTotal++
		c.report(false)
	}
	for _, name := range c.Names {
		info := infos[name]
		if info == nil || !c.Recursive {
			c.progress.FilesTotal++
			continue
		}
		if err := walk(c.ctx, c.Src, c.Src.Join(c.SrcDir, name), info, count, func() {}); err != nil {
			return err
		}
	}
	c.progress.Scanning = false
	c.report(true)
	for _, name := range c.Names {
		p, info := c.Src.Join(c.SrcDir, name), infos[name]
		if info == nil {
			err := c.retry(p, "", func() (err error) { info, err = c.Src.Lstat(p); return })
			if err != nil {
				if err := c.skipped(err, 1, 0); err != nil {
					return err
				}
				continue
			}
		}
		if _, err := c.entry(p, info, true); err != nil {
			return err
		}
	}
	return nil
}

// entry changes p, with info from Lstat or from reading its folder, and
// with Recursive what is in it. With verify it checks that the file system
// took the change. changed is false if there was nothing to change.
func (c *changer) entry(p string, info fs.FileInfo, verify bool) (changed bool, err error) {
	if err := c.Pause.Wait(c.ctx); err != nil {
		return false, err
	}
	c.progress.Current = p
	if c.SrcGuard != nil {
		dir := c.Src.Dir(p)
		ok := !c.skipDirs[dir]
		if ok {
			// The mode changes after the owner. Ask now, not when half is done.
			var newOwner *uint32
			if c.ModeMask != 0 && info.Mode()&fs.ModeSymlink == 0 {
				newOwner = c.UID
			}
			ok, err = c.askUnsafe(c.SrcGuard, dir, func() error { return c.SrcGuard.CheckEntry(dir, info, newOwner) })
			if err != nil {
				return false, err
			}
		}
		if !ok {
			c.skipDirs[dir] = true
			n := int64(1)
			if c.Recursive {
				n = c.countTree(p)
			}
			return false, c.skipped(errSkipped, n, 0)
		}
	}
	if info.Mode()&fs.ModeSymlink != 0 {
		return c.link(p, info)
	}
	if info.IsDir() && c.Recursive {
		info, err = c.contents(p, info)
		if errors.Is(err, errSkipped) {
			return false, c.skipped(err, max(c.countTree(p), 1), 0)
		}
		if err != nil {
			return false, err
		}
	}
	// The folder comes after what is in it: its new owner or permissions may
	// not let us in.
	if changed, err = c.apply(p, info, verify); err != nil {
		return false, c.skipped(err, 1, 0)
	}
	c.done()
	return changed, nil
}

func (c *changer) done() {
	c.result.Files++
	c.progress.FilesDone++
	c.report(false)
}

// link changes the owner of the link p itself; its permissions mean nothing.
func (c *changer) link(p string, info fs.FileInfo) (changed bool, err error) {
	leave := func() {
		c.result.Skipped++
		c.progress.FilesDone++
		c.report(false)
	}
	if _, _, ok := c.owner(info); !ok {
		leave()
		return false, nil
	}
	unsupported := false
	err = c.retry(p, "", func() error {
		now, err := c.Src.Lstat(p) // see set
		if err != nil {
			return err
		}
		uid, gid, ok := c.owner(now)
		if !ok {
			return nil
		}
		err = c.Src.Lchown(p, uid, gid)
		unsupported = errors.Is(err, errors.ErrUnsupported)
		if unsupported {
			return nil
		}
		return err
	})
	if err != nil {
		return false, c.skipped(err, 1, 0)
	}
	if unsupported {
		leave()
		return false, nil
	}
	c.done()
	return true, nil
}

// contents changes everything in the folder p, and returns p's new info. If
// the new permissions are what lets us in, p gets them first; it returns
// errSkipped if that fails and the user skips the folder.
func (c *changer) contents(p string, info fs.FileInfo) (fs.FileInfo, error) {
	if have, want := vfs.UnixMode(info.Mode()), c.mode(info.Mode()); have&enterBits != enterBits &&
		want&enterBits == enterBits {
		err := c.retry(p, "", func() error {
			now, err := c.lstat(p) // see set
			if err != nil {
				return err
			}
			if err := c.Src.Chmod(p, vfs.FileMode(c.mode(now.Mode()))); err != nil {
				return err
			}
			if now, err = c.lstat(p); err == nil {
				info = now
			}
			return err
		})
		if err != nil {
			return nil, err
		}
	}
	var entries []fs.FileInfo
	replaced := false
	err := c.retry(p, "", func() error {
		// Over SFTP, ReadDir follows a link that somebody put here since the
		// parent was read, or puts here now.
		if _, err := c.lstat(p); err != nil {
			replaced = true
			return err
		}
		var err error
		if entries, err = c.Src.ReadDir(p); err != nil {
			replaced = false
			return err
		}
		now, err := c.lstat(p)
		if replaced = err != nil; !replaced {
			info = now
		}
		return err
	})
	if err != nil {
		if replaced {
			return nil, err
		}
		// The folder itself can still change.
		return info, c.skipped(err, 0, 0)
	}
	// Checking one entry of each folder is enough to notice a file system
	// that ignores changes, and saves a round trip for the others.
	verify := true
	for _, e := range entries {
		if err := c.Src.CheckName(e.Name()); err != nil {
			if err := c.refuse(p, "", err, 0, 0); err != nil {
				return nil, err
			}
			continue
		}
		changed, err := c.entry(c.Src.Join(p, e.Name()), e, verify)
		if err != nil {
			return nil, err
		}
		verify = verify && !changed
	}
	return info, nil
}

// apply changes p, asking when it fails.
func (c *changer) apply(p string, info fs.FileInfo, verify bool) (changed bool, err error) {
	first := true
	err = c.retry(p, "", func() error {
		if !first {
			now, err := c.lstat(p)
			if err != nil {
				return err
			}
			info = now
		}
		first = false
		did, err := c.set(p, info, verify)
		changed = changed || did
		return err
	})
	return changed, err
}

// owner returns the owner and group that an entry with info gets; ok is
// false if it has them already.
func (a *Attributes) owner(info fs.FileInfo) (uid, gid uint32, ok bool) {
	haveUID, haveGID, _ := vfs.Owner(info)
	uid, gid = haveUID, haveGID
	if a.UID != nil {
		uid = *a.UID
	}
	if a.GID != nil {
		gid = *a.GID
	}
	return uid, gid, uid != haveUID || gid != haveGID
}

func (c *changer) set(p string, info fs.FileInfo, verify bool) (changed bool, err error) {
	if _, _, ok := vfs.Owner(info); !ok {
		return false, errNoAttributes
	}
	if _, _, newOwner := c.owner(info); !newOwner && c.mode(info.Mode()) == vfs.UnixMode(info.Mode()) {
		return false, nil
	}
	// info may be from reading the folder, long ago. What does not change must
	// stay as it is now, and SFTP would follow a link that is there since.
	if info, err = c.lstat(p); err != nil {
		return false, err
	}
	// The owner first: changing it takes setuid and setgid away.
	uid, gid, newOwner := c.owner(info)
	if newOwner {
		if err := c.Src.Lchown(p, uid, gid); err != nil {
			return false, err
		}
		changed = true
		if c.ModeMask != 0 {
			if info, err = c.lstat(p); err != nil {
				return changed, err
			}
		}
	}
	want := c.mode(info.Mode())
	newMode := want != vfs.UnixMode(info.Mode())
	if newMode {
		if err := c.Src.Chmod(p, vfs.FileMode(want)); err != nil {
			return changed, err
		}
		changed = true
	}
	if !changed || !verify {
		return changed, nil
	}
	// Some file systems (FAT) and servers say it worked and change nothing.
	if info, err = c.lstat(p); err != nil {
		return changed, err
	}
	if haveUID, haveGID, _ := vfs.Owner(info); newOwner && (haveUID != uid || haveGID != gid) {
		return changed, fmt.Errorf("the file system did not change the owner: it is still %d:%d", haveUID, haveGID)
	}
	if have := vfs.UnixMode(info.Mode()); newMode && have != want {
		return changed, fmt.Errorf("the file system did not take the permissions %04o: they are %04o", want, have)
	}
	return changed, nil
}

// lstat is Lstat for an entry that was not a link.
func (c *changer) lstat(p string) (fs.FileInfo, error) {
	info, err := c.Src.Lstat(p)
	if err == nil && info.Mode()&fs.ModeSymlink != 0 {
		return nil, &fs.PathError{Op: "change", Path: p, Err: errBecameLink}
	}
	return info, err
}
