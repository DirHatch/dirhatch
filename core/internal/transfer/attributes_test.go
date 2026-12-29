// SPDX-License-Identifier: MPL-2.0

//go:build unix

package transfer

import (
	"context"
	"errors"
	"io/fs"
	"os"
	"path/filepath"
	"strings"
	"syscall"
	"testing"
	"time"

	"github.com/DirHatch/dirhatch/core/internal/vfs"
)

func modeOf(t *testing.T, p string) uint32 {
	t.Helper()
	info, err := os.Lstat(p)
	if err != nil {
		t.Fatal(err)
	}
	return vfs.UnixMode(info.Mode())
}

// change runs Change on names in dir through a Tree, as for the local disk.
func change(t *testing.T, dir string, a *asker, attributes Attributes, names ...string) (Result, Progress) {
	t.Helper()
	tree, done := vfs.NewTree(dir)
	defer done()
	var last Progress
	result, err := Change(context.Background(), Options{Src: tree, SrcDir: dir, Names: names, Ask: a.ask,
		Progress: func(p Progress) { last = p }}, attributes)
	if err != nil {
		t.Fatal(err)
	}
	return result, last
}

func TestAttributesMode(t *testing.T) {
	for _, tc := range []struct {
		have       fs.FileMode
		mask, mode uint32
		ifAny      bool
		want       uint32
	}{
		{0o644, 0o020, 0o020, false, 0o664},
		{0o755 | fs.ModeSetgid | fs.ModeDir, 0o777, 0o700, false, 0o2700},
		{0o755 | fs.ModeSetgid | fs.ModeDir, 0o7777, 0o700, false, 0o700},
		{0o644, 0o777, 0o755, false, 0o755},
		{0o600, 0o777, 0o755, true, 0o644},
		{0o700, 0o777, 0o755, true, 0o755},
		{0o600 | fs.ModeDir, 0o777, 0o755, true, 0o755},
		{0o755, 0o111, 0, true, 0o644},
		{0o755, 0o4000, 0o4000, false, 0o4755},
		{0o777 | fs.ModeSticky | fs.ModeDir, 0, 0, false, 0o1777},
	} {
		a := Attributes{ModeMask: tc.mask, Mode: tc.mode, ExecuteIfAny: tc.ifAny}
		if got := a.mode(tc.have); got != tc.want {
			t.Errorf("%v with %+v: %04o, want %04o", tc.have, a, got, tc.want)
		}
	}
}

func TestChangeMode(t *testing.T) {
	src, keep := dirs(t)
	write(t, filepath.Join(src, "tree", "sub", "a.txt"), "a", time.Time{})
	write(t, filepath.Join(src, "tree", "run.sh"), "r", time.Time{})
	write(t, filepath.Join(src, "other.txt"), "o", time.Time{})
	write(t, filepath.Join(keep, "target.txt"), "t", time.Time{})
	write(t, filepath.Join(keep, "folder", "inside.txt"), "i", time.Time{})
	os.Symlink(filepath.Join(keep, "target.txt"), filepath.Join(src, "tree", "link"))
	os.Symlink(filepath.Join(keep, "folder"), filepath.Join(src, "tree", "dirlink"))
	for p, mode := range map[string]os.FileMode{
		filepath.Join(src, "tree"):                  0o755,
		filepath.Join(src, "tree", "sub"):           0o755,
		filepath.Join(src, "tree", "sub", "a.txt"):  0o644,
		filepath.Join(src, "tree", "run.sh"):        0o744,
		filepath.Join(src, "other.txt"):             0o604,
		filepath.Join(keep, "target.txt"):           0o644,
		filepath.Join(keep, "folder"):               0o755,
		filepath.Join(keep, "folder", "inside.txt"): 0o644,
	} {
		if err := os.Chmod(p, mode); err != nil {
			t.Fatal(err)
		}
	}
	a := &asker{}

	// Not recursive: only the entries themselves, only the bits in the mask.
	result, last := change(t, src, a, Attributes{ModeMask: 0o020, Mode: 0o020}, "tree", "other.txt")
	if result.Files != 2 || last.FilesTotal != 2 || last.FilesDone != 2 {
		t.Fatalf("result %+v, progress %+v", result, last)
	}
	if modeOf(t, filepath.Join(src, "tree")) != 0o775 || modeOf(t, filepath.Join(src, "other.txt")) != 0o624 ||
		modeOf(t, filepath.Join(src, "tree", "run.sh")) != 0o744 {
		t.Fatal("wrong modes")
	}

	// Recursive, with X: a.txt does not become a program. This also takes
	// away the right to enter the folders, after they are done.
	result, last = change(t, src, a, Attributes{ModeMask: 0o777, Mode: 0o011, Recursive: true, ExecuteIfAny: true}, "tree")
	defer os.Chmod(filepath.Join(src, "tree"), 0o755)
	if modeOf(t, filepath.Join(src, "tree")) != 0o011 {
		t.Fatalf("tree has %04o", modeOf(t, filepath.Join(src, "tree")))
	}
	if result.Files != 4 || result.Skipped != 2 || result.Errors != 0 || last.FilesTotal != 6 || last.FilesDone != 6 {
		t.Fatalf("result %+v, progress %+v", result, last)
	}

	// And back: the folders are opened first, so that they can be read. The
	// count before could not see into them.
	result, _ = change(t, src, a, Attributes{ModeMask: 0o777, Mode: 0o750, Recursive: true, ExecuteIfAny: true}, "tree")
	for p, want := range map[string]uint32{"": 0o750, "sub": 0o750, "sub/a.txt": 0o640, "run.sh": 0o750} {
		if got := modeOf(t, filepath.Join(src, "tree", p)); got != want {
			t.Errorf("tree/%s has %04o, want %04o", p, got, want)
		}
	}
	if result.Files != 4 || len(a.asked) != 0 {
		t.Fatalf("result %+v, asked %+v", result, a.asked)
	}

	// Nothing was changed through the links.
	if modeOf(t, filepath.Join(keep, "target.txt")) != 0o644 || modeOf(t, filepath.Join(keep, "folder")) != 0o755 ||
		modeOf(t, filepath.Join(keep, "folder", "inside.txt")) != 0o644 {
		t.Fatal("changed through a link")
	}
}

func TestChangeAsksAboutFailures(t *testing.T) {
	if os.Geteuid() == 0 {
		t.Skip("root may change everything")
	}
	src, _ := dirs(t)
	write(t, filepath.Join(src, "a.txt"), "a", time.Time{})
	os.Symlink("a.txt", filepath.Join(src, "link"))
	root := uint32(0)
	a := &asker{answers: []Answer{{Action: Skip}, {Action: Skip}, {Action: Skip}}}
	result, last := change(t, src, a, Attributes{UID: &root}, "a.txt", "link", "gone")
	if result.Errors != 3 || result.Files != 0 || last.FilesDone != 3 || len(a.asked) != 3 ||
		!errors.Is(a.asked[0].Err, fs.ErrPermission) || !errors.Is(a.asked[2].Err, fs.ErrNotExist) {
		t.Fatalf("result %+v, progress %+v, asked %+v", result, last, a.asked)
	}

	// The owner it has already is no change.
	me := uint32(os.Getuid())
	a = &asker{}
	if result, _ := change(t, src, a, Attributes{UID: &me}, "a.txt", "link"); result.Files != 1 || result.Skipped != 1 {
		t.Fatalf("result %+v", result)
	}
}

// stubborn is a file system that ignores chmod, like FAT.
type stubborn struct{ vfs.Local }

func (stubborn) Chmod(string, fs.FileMode) error { return nil }

func TestChangeNoticesIgnoredChanges(t *testing.T) {
	src, _ := dirs(t)
	write(t, filepath.Join(src, "a.txt"), "a", time.Time{})
	os.Chmod(filepath.Join(src, "a.txt"), 0o644)
	a := &asker{answers: []Answer{{Action: Skip}}}
	_, err := Change(context.Background(), Options{Src: stubborn{}, SrcDir: src, Names: []string{"a.txt"}, Ask: a.ask},
		Attributes{ModeMask: 0o777, Mode: 0o600})
	if err != nil || len(a.asked) != 1 || !strings.Contains(a.asked[0].Err.Error(), "0600: they are 0644") {
		t.Fatalf("%v, asked %+v", err, a.asked)
	}
}

// In a root panel, changing an entry asks first if others can replace it
// with a link, once for each folder.
func TestChangeGuard(t *testing.T) {
	// With umask 002, the test's own folders are group-writable.
	defer syscall.Umask(syscall.Umask(0o022))
	me := uint32(os.Getuid())
	for _, action := range []Action{Skip, Continue} {
		src, _ := dirs(t)
		write(t, filepath.Join(src, "tree", "open", "a.txt"), "a", time.Time{})
		write(t, filepath.Join(src, "tree", "open", "b.txt"), "b", time.Time{})
		write(t, filepath.Join(src, "tree", "c.txt"), "c", time.Time{})
		open := filepath.Join(src, "tree", "open")
		os.Chmod(filepath.Join(src, "tree"), 0o755)
		os.Chmod(open, 0o777)
		for _, p := range []string{filepath.Join(open, "a.txt"), filepath.Join(open, "b.txt"),
			filepath.Join(src, "tree", "c.txt")} {
			os.Chmod(p, 0o644)
		}
		a := &asker{answers: []Answer{{Action: action}}}
		result, err := Change(context.Background(), Options{Src: vfs.Local{}, SrcDir: src, Names: []string{"tree"},
			Ask: a.ask, SrcGuard: vfs.NewGuard(vfs.Local{}, 0, me)},
			Attributes{ModeMask: 0o004, Recursive: true})
		if err != nil {
			t.Fatal(err)
		}
		if len(a.asked) != 1 || a.asked[0].Kind != Unsafe || a.asked[0].Src != open {
			t.Fatalf("%v: asked %+v", action, a.asked)
		}
		want, errs := uint32(0o640), int64(0)
		if action == Skip {
			want, errs = 0o644, 2
		}
		if modeOf(t, filepath.Join(open, "a.txt")) != want || modeOf(t, filepath.Join(open, "b.txt")) != want ||
			modeOf(t, filepath.Join(src, "tree", "c.txt")) != 0o640 || modeOf(t, open) != 0o773 || result.Errors != errs {
			t.Fatalf("%v: wrong modes, result %+v", action, result)
		}
	}
}

// Folders that cannot be read, entered, or both.
func TestChangeRepairsFolders(t *testing.T) {
	for _, mode := range []os.FileMode{0, 0o300, 0o600, 0o644} {
		src, _ := dirs(t)
		tree := filepath.Join(src, "tree")
		write(t, filepath.Join(tree, "a.txt"), "a", time.Time{})
		for _, recursive := range []bool{false, true} {
			os.Chmod(filepath.Join(tree, "a.txt"), 0o600)
			os.Chmod(tree, mode)
			a := &asker{}
			change(t, src, a, Attributes{ModeMask: 0o777, Mode: 0o755, Recursive: recursive}, "tree")
			if got := modeOf(t, tree); got != 0o755 || len(a.asked) != 0 {
				t.Errorf("%04o, recursive %v: now %04o, asked %+v", mode, recursive, got, a.asked)
			}
			os.Chmod(tree, 0o755)
			if got := modeOf(t, filepath.Join(tree, "a.txt")); recursive && got != 0o755 {
				t.Errorf("%04o: a.txt has %04o", mode, got)
			}
		}
	}
}

// vanishing is a file system where a folder is gone after its chmod.
type vanishing struct {
	vfs.Local
	gone *bool
}

func (v vanishing) Chmod(p string, mode fs.FileMode) error {
	*v.gone = true
	return v.Local.Chmod(p, mode)
}

func (v vanishing) Lstat(p string) (fs.FileInfo, error) {
	if *v.gone {
		return nil, &fs.PathError{Op: "lstat", Path: p, Err: fs.ErrNotExist}
	}
	return v.Local.Lstat(p)
}

func TestChangeFolderVanishes(t *testing.T) {
	src, _ := dirs(t)
	tree := filepath.Join(src, "tree")
	os.Mkdir(tree, 0o700)
	os.Chmod(tree, 0)
	a := &asker{answers: []Answer{{Action: Skip}}}
	result, err := Change(context.Background(), Options{Src: vanishing{gone: new(bool)}, SrcDir: src,
		Names: []string{"tree"}, Ask: a.ask}, Attributes{ModeMask: 0o777, Mode: 0o755, Recursive: true})
	if err != nil || result.Errors != 1 || len(a.asked) != 1 {
		t.Fatalf("%v, result %+v, asked %+v", err, result, a.asked)
	}
}

// One question is enough for a folder that others can replace, and whose
// entries they can replace too.
func TestChangeGuardAsksOnce(t *testing.T) {
	defer syscall.Umask(syscall.Umask(0o022))
	src, _ := dirs(t)
	docs := filepath.Join(src, "docs")
	write(t, filepath.Join(docs, "a.txt"), "a", time.Time{})
	os.Chmod(src, 0o777)
	os.Chmod(docs, 0o777)
	a := &asker{answers: []Answer{{Action: Continue}}}
	_, err := Change(context.Background(), Options{Src: vfs.Local{}, SrcDir: docs, Names: []string{"a.txt"},
		Ask: a.ask, SrcGuard: vfs.NewGuard(vfs.Local{}, 0, uint32(os.Getuid()))},
		Attributes{ModeMask: 0o777, Mode: 0o600})
	if err != nil || len(a.asked) != 1 || a.asked[0].Kind != Unsafe || modeOf(t, filepath.Join(docs, "a.txt")) != 0o600 {
		t.Fatalf("%v, asked %+v", err, a.asked)
	}
}

// swapping is a file system that follows links, like SFTP, where somebody
// puts a link in the place of other while the first entry changes.
type swapping struct {
	vfs.Local
	other, target string
	done          *bool
}

func (s swapping) Chmod(p string, mode fs.FileMode) error {
	if !*s.done {
		*s.done = true
		os.Remove(s.other)
		os.Symlink(s.target, s.other)
	}
	return s.Local.Chmod(p, mode)
}

func TestChangeDoesNotFollowNewLinks(t *testing.T) {
	src, keep := dirs(t)
	for _, name := range []string{"a", "b"} {
		write(t, filepath.Join(src, "tree", name), name, time.Time{})
		os.Chmod(filepath.Join(src, "tree", name), 0o600)
	}
	target := filepath.Join(keep, "target")
	write(t, target, "t", time.Time{})
	os.Chmod(target, 0o600)
	a := &asker{answers: []Answer{{Action: Skip}}}
	fsys := swapping{other: filepath.Join(src, "tree", "b"), target: target, done: new(bool)}
	_, err := Change(context.Background(), Options{Src: fsys, SrcDir: src, Names: []string{"tree"}, Ask: a.ask},
		Attributes{ModeMask: 0o777, Mode: 0o777, Recursive: true})
	if err != nil || len(a.asked) != 1 || !errors.Is(a.asked[0].Err, errBecameLink) || modeOf(t, target) != 0o600 {
		t.Fatalf("%v, asked %+v, target %04o", err, a.asked, modeOf(t, target))
	}
}

// The same for a folder: nothing behind the link changes, and one question
// is enough.
func TestChangeDoesNotEnterNewLinks(t *testing.T) {
	src, keep := dirs(t)
	write(t, filepath.Join(src, "tree", "a"), "a", time.Time{})
	write(t, filepath.Join(src, "tree", "b", "x"), "x", time.Time{})
	os.Chmod(filepath.Join(src, "tree", "a"), 0o600)
	os.Rename(filepath.Join(src, "tree", "b", "x"), filepath.Join(src, "x"))
	target := filepath.Join(keep, "private", "file")
	write(t, target, "t", time.Time{})
	os.Chmod(target, 0o600)
	a := &asker{answers: []Answer{{Action: Skip}}}
	fsys := swapping{other: filepath.Join(src, "tree", "b"), target: filepath.Dir(target), done: new(bool)}
	_, err := Change(context.Background(), Options{Src: fsys, SrcDir: src, Names: []string{"tree"}, Ask: a.ask},
		Attributes{ModeMask: 0o777, Mode: 0o777, Recursive: true})
	if err != nil || len(a.asked) != 1 || !errors.Is(a.asked[0].Err, errBecameLink) || modeOf(t, target) != 0o600 {
		t.Fatalf("%v, asked %+v, target %04o", err, a.asked, modeOf(t, target))
	}
}

// staleOwner is a file system whose folder lists the owner and group that a
// file had before. It notes the owners it is asked to set.
type staleOwner struct {
	vfs.Local
	set *[2]uint32
}

type ownedInfo struct {
	fs.FileInfo
	stat *syscall.Stat_t
}

func (i ownedInfo) Sys() any { return i.stat }

func (s staleOwner) ReadDir(p string) ([]fs.FileInfo, error) {
	infos, err := s.Local.ReadDir(p)
	for i, info := range infos {
		stat := *info.Sys().(*syscall.Stat_t)
		stat.Uid += 5
		infos[i] = ownedInfo{info, &stat}
	}
	return infos, err
}

func (s staleOwner) Lchown(p string, uid, gid uint32) error {
	if filepath.Base(p) == "f" {
		*s.set = [2]uint32{uid, gid}
	}
	return nil
}

// Changing only the group keeps the user that the file has now.
func TestChangeKeepsNewOwner(t *testing.T) {
	src, _ := dirs(t)
	write(t, filepath.Join(src, "tree", "f"), "f", time.Time{})
	var set [2]uint32
	group := uint32(4242)
	_, err := Change(context.Background(), Options{Src: staleOwner{set: &set}, SrcDir: src, Names: []string{"tree"},
		Ask: func(context.Context, Question) (Answer, error) { return Answer{Action: Skip}, nil }},
		Attributes{GID: &group, Recursive: true})
	if want := [2]uint32{uint32(os.Getuid()), group}; err != nil || set != want {
		t.Fatalf("%v, set %v, want %v", err, set, want)
	}
}

// giveaway is a file system that notes changes and ignores them.
type giveaway struct {
	vfs.Local
	calls *[]string
}

func (g giveaway) Lchown(string, uint32, uint32) error {
	*g.calls = append(*g.calls, "chown")
	return nil
}

func (g giveaway) Chmod(string, fs.FileMode) error {
	*g.calls = append(*g.calls, "chmod")
	return nil
}

// In a sticky folder like /tmp, a new owner could replace the file before
// its mode changes: that needs a question, before anything changes.
func TestChangeGuardNewOwner(t *testing.T) {
	defer syscall.Umask(syscall.Umask(0o022))
	me := uint32(os.Getuid())
	bob := me + 1000
	for _, tc := range []struct {
		name       string
		attributes Attributes
		asks       bool
	}{
		{"owner and mode", Attributes{UID: &bob, ModeMask: 0o777, Mode: 0o666}, true},
		{"owner", Attributes{UID: &bob}, false},
		{"mode", Attributes{ModeMask: 0o777, Mode: 0o666}, false},
		{"trusted owner and mode", Attributes{UID: &me, ModeMask: 0o777, Mode: 0o666}, false},
	} {
		src, _ := dirs(t)
		write(t, filepath.Join(src, "f"), "f", time.Time{})
		os.Chmod(src, 0o777|fs.ModeSticky)
		var calls []string
		// The questions about ignored changes do not count.
		unsafe := 0
		_, err := Change(context.Background(), Options{Src: giveaway{calls: &calls}, SrcDir: src, Names: []string{"f"},
			SrcGuard: vfs.NewGuard(vfs.Local{}, 0, me),
			Ask: func(_ context.Context, q Question) (Answer, error) {
				if q.Kind == Unsafe {
					unsafe++
				}
				return Answer{Action: Skip}, nil
			}}, tc.attributes)
		if err != nil || (unsafe == 1) != tc.asks || (len(calls) == 0) != tc.asks {
			t.Errorf("%s: %v, %d questions, then %v", tc.name, err, unsafe, calls)
		}
	}
}

func TestMeasure(t *testing.T) {
	src, keep := dirs(t)
	write(t, filepath.Join(src, "tree", "sub", "a.txt"), "12345", time.Time{})
	write(t, filepath.Join(src, "b.txt"), "123", time.Time{})
	write(t, filepath.Join(src, "not-counted.txt"), "1", time.Time{})
	write(t, filepath.Join(keep, "big.txt"), "1234567890", time.Time{})
	os.Symlink(keep, filepath.Join(src, "tree", "link"))
	names := []string{"tree", "b.txt", "missing"}
	m, err := Measure(context.Background(), vfs.Local{}, src, names, func(Measured) {})
	if err != nil || m != (Measured{Files: 3, Folders: 2, Bytes: 8}) {
		t.Fatalf("%+v, %v", m, err)
	}
	// With many names it reads the folder instead.
	for len(names) < manyNames {
		names = append(names, "missing"+strings.Repeat("x", len(names)))
	}
	if m2, err := Measure(context.Background(), vfs.Local{}, src, names, func(Measured) {}); err != nil || m2 != m {
		t.Fatalf("%+v, %v", m2, err)
	}
	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	if _, err := Measure(ctx, vfs.Local{}, src, names, func(Measured) {}); !errors.Is(err, context.Canceled) {
		t.Fatalf("cancelled: %v", err)
	}
	if _, err := Measure(context.Background(), vfs.Local{}, src, []string{".."}, func(Measured) {}); !isCode(err, CodeInvalidName) {
		t.Fatalf("..: %v", err)
	}
}

// Needs root: only root can give files away.
func TestChangeOwnerAsRoot(t *testing.T) {
	if os.Geteuid() != 0 {
		t.Skip("needs root")
	}
	src, keep := dirs(t)
	write(t, filepath.Join(src, "tree", "sub", "a"), "a", time.Time{})
	write(t, filepath.Join(src, "tree", "prog"), "p", time.Time{})
	write(t, filepath.Join(keep, "target"), "t", time.Time{})
	os.Symlink(filepath.Join(keep, "target"), filepath.Join(src, "tree", "link"))
	os.Chmod(filepath.Join(src, "tree", "prog"), 0o755|fs.ModeSetuid)
	os.Chmod(filepath.Join(src, "tree", "sub", "a"), 0o644)
	owner := func(p string) [2]uint32 {
		info, err := os.Lstat(p)
		if err != nil {
			t.Fatal(err)
		}
		uid, gid, _ := vfs.Owner(info)
		return [2]uint32{uid, gid}
	}
	uid, gid := uint32(1234), uint32(2345)
	a := &asker{}
	result, _ := change(t, src, a, Attributes{UID: &uid, Recursive: true}, "tree")
	if result.Files != 5 || result.Skipped != 0 || len(a.asked) != 0 {
		t.Fatalf("result %+v, asked %+v", result, a.asked)
	}
	for _, p := range []string{"", "sub", "sub/a", "prog", "link"} {
		if got := owner(filepath.Join(src, "tree", p)); got[0] != uid {
			t.Errorf("tree/%s belongs to %v", p, got)
		}
	}
	if owner(filepath.Join(keep, "target"))[0] != 0 {
		t.Error("changed the target of a link")
	}
	// Both at once: the owner first, or setuid would be lost.
	dir := filepath.Join(src, "tree")
	change(t, dir, a, Attributes{GID: &gid, ModeMask: 0o4000, Mode: 0o4000}, "prog")
	if got := owner(filepath.Join(dir, "prog")); got != [2]uint32{uid, gid} || modeOf(t, filepath.Join(dir, "prog")) != 0o4755 {
		t.Errorf("prog belongs to %v with %04o", got, modeOf(t, filepath.Join(dir, "prog")))
	}
	if len(a.asked) != 0 {
		t.Errorf("asked %+v", a.asked)
	}
}
