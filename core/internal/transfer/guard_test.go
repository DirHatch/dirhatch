// SPDX-License-Identifier: MPL-2.0

//go:build unix

package transfer

import (
	"context"
	"os"
	"path/filepath"
	"strings"
	"syscall"
	"testing"
	"time"

	"github.com/DirHatch/dirhatch/core/internal/vfs"
)

// Local jobs go through vfs.Tree: copying, moving, and deleting work as with
// plain paths.
func TestJobsThroughTree(t *testing.T) {
	src, dst := dirs(t)
	old := time.Date(2020, 5, 6, 7, 8, 9, 0, time.UTC)
	write(t, filepath.Join(src, "dir", "a.txt"), "alpha", old)
	write(t, filepath.Join(src, "dir", "sub", "b.txt"), "beta", time.Time{})
	os.Chmod(filepath.Join(src, "dir", "sub", "b.txt"), 0o640)
	os.Symlink("a.txt", filepath.Join(src, "dir", "link"))
	os.Chtimes(filepath.Join(src, "dir"), old, old)
	trees := func() (Options, func()) {
		srcFS, closeSrc := vfs.NewTree(src)
		dstFS, closeDst := vfs.NewTree(dst)
		return Options{Src: srcFS, SrcDir: src, Dst: dstFS, Dest: dst, SameFS: true},
			func() { closeSrc(); closeDst() }
	}

	opts, done := trees()
	opts.Names = []string{"dir"}
	run(t, opts)
	done()
	want := "dir/|dir/a.txt|dir/link -> a.txt|dir/sub/|dir/sub/b.txt"
	if got := strings.Join(tree(t, dst), "|"); got != want {
		t.Fatalf("copied %s", got)
	}
	info, _ := os.Stat(filepath.Join(dst, "dir"))
	sub, _ := os.Stat(filepath.Join(dst, "dir", "sub", "b.txt"))
	if read(t, filepath.Join(dst, "dir", "sub", "b.txt")) != "beta" || !info.ModTime().Equal(old) ||
		sub.Mode().Perm() != 0o640 {
		t.Fatalf("folder time %v, file mode %v", info.ModTime(), sub.Mode())
	}

	// A move into a new name, then a delete.
	opts, done = trees()
	opts.Names, opts.Dest, opts.Move = []string{"dir"}, filepath.Join(dst, "moved"), true
	run(t, opts)
	done()
	if got := strings.Join(tree(t, src), "|"); got != "" {
		t.Fatalf("left after the move: %s", got)
	}
	del, done := trees()
	del = Options{Src: del.Dst, SrcDir: dst, Names: []string{"dir", "moved"}, Ask: (&asker{}).ask}
	if _, err := Remove(context.Background(), del); err != nil {
		t.Fatal(err)
	}
	done()
	if got := strings.Join(tree(t, dst), "|"); got != "" {
		t.Fatalf("left after deleting: %s", got)
	}
}

// In a root panel, a folder that other users can change is asked about
// before entries are removed from it or created in it: they could swap a
// folder in it for a link.
func TestGuardAsksAboutFoldersOthersCanChange(t *testing.T) {
	// Copied folders get the source mode minus the umask; with umask 002
	// the copy of "open" would be group-writable and asked about too.
	defer syscall.Umask(syscall.Umask(0o022))
	me := uint32(os.Getuid())
	for _, action := range []Action{Skip, Continue} {
		src, dst := dirs(t)
		write(t, filepath.Join(src, "tree", "f.txt"), "f", time.Time{})
		write(t, filepath.Join(src, "tree", "open", "sub", "g.txt"), "g", time.Time{})
		if err := os.Chmod(filepath.Join(src, "tree", "open"), 0o777); err != nil {
			t.Fatal(err)
		}
		if err := os.Mkdir(filepath.Join(dst, "open"), 0o755); err != nil {
			t.Fatal(err)
		}
		if err := os.Chmod(filepath.Join(dst, "open"), 0o777); err != nil {
			t.Fatal(err)
		}

		// Copying into a folder that anybody can change.
		a := &asker{answers: []Answer{{Action: action}}}
		opts := Options{Src: vfs.Local{}, SrcDir: src, Names: []string{"tree"}, Dst: vfs.Local{},
			Dest: filepath.Join(dst, "open"), DstGuard: vfs.NewGuard(vfs.Local{}, 0, me), Ask: a.ask}
		result, _, _ := run(t, opts)
		if len(a.asked) != 1 || a.asked[0].Kind != Unsafe || a.asked[0].Src != filepath.Join(dst, "open", "tree") ||
			!strings.Contains(a.asked[0].Err.Error(), "other users") {
			t.Fatalf("%v: asked %+v", action, a.asked)
		}
		copied := strings.Join(tree(t, filepath.Join(dst, "open")), "|")
		if action == Skip && (copied != "tree/" || result.Errors != 1) {
			t.Fatalf("skipped, but copied %s (%+v)", copied, result)
		}
		if action == Continue && copied != "tree/|tree/f.txt|tree/open/|tree/open/sub/|tree/open/sub/g.txt" {
			t.Fatalf("continued, but copied %s", copied)
		}

		// Deleting: f.txt goes either way; open/sub can be swapped.
		a = &asker{answers: []Answer{{Action: action}}}
		del := removeOpts(src, "tree")
		del.Ask, del.SrcGuard = a.ask, vfs.NewGuard(vfs.Local{}, 0, me)
		result, err := Remove(context.Background(), del)
		if err != nil {
			t.Fatal(err)
		}
		if len(a.asked) != 1 || a.asked[0].Src != filepath.Join(src, "tree", "open", "sub") {
			t.Fatalf("%v: asked %+v", action, a.asked)
		}
		left := strings.Join(tree(t, src), "|")
		if action == Skip && (left != "tree/|tree/open/|tree/open/sub/|tree/open/sub/g.txt" || result.Errors != 1) {
			t.Fatalf("skipped, but left %s (%+v)", left, result)
		}
		if action == Continue && left != "" {
			t.Fatalf("continued, but left %s", left)
		}
	}
}
