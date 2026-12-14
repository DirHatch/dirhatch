// SPDX-License-Identifier: MPL-2.0

package transfer

import (
	"context"
	"errors"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
	"time"

	"github.com/DirHatch/dirhatch/core/internal/vfs"
)

func removeOpts(dir string, names ...string) Options {
	return Options{Src: vfs.Local{}, SrcDir: dir, Names: names}
}

func TestRemove(t *testing.T) {
	src, keep := dirs(t)
	write(t, filepath.Join(src, "tree", "a.txt"), "a", time.Time{})
	write(t, filepath.Join(src, "tree", "sub", "b.txt"), "b", time.Time{})
	write(t, filepath.Join(src, "file.txt"), "f", time.Time{})
	write(t, filepath.Join(keep, "target.txt"), "t", time.Time{})
	write(t, filepath.Join(keep, "folder", "inside.txt"), "i", time.Time{})
	if runtime.GOOS != "windows" {
		// Links are removed, not what they point to.
		os.Symlink(filepath.Join(keep, "target.txt"), filepath.Join(src, "tree", "link"))
		os.Symlink(filepath.Join(keep, "folder"), filepath.Join(src, "dirlink"))
	}
	names := []string{"tree", "file.txt"}
	if runtime.GOOS != "windows" {
		names = append(names, "dirlink")
	}
	a := &asker{}
	opts := removeOpts(src, names...)
	opts.Ask = a.ask
	var last Progress
	opts.Progress = func(p Progress) { last = p }
	result, err := Remove(context.Background(), opts)
	if err != nil {
		t.Fatal(err)
	}
	if got := tree(t, src); len(got) != 0 {
		t.Fatalf("left: %v", got)
	}
	if got := strings.Join(tree(t, keep), "|"); got != "folder/|folder/inside.txt|target.txt" {
		t.Fatalf("outside the deleted entries: %s", got)
	}
	entries := int64(len(names) + 4) // tree/a.txt, tree/sub, tree/sub/b.txt, (tree/link or nothing)
	if runtime.GOOS == "windows" {
		entries--
	}
	if result.Files != entries || last.FilesDone != entries || last.FilesTotal != entries || len(a.asked) != 0 {
		t.Fatalf("result %+v, progress %+v, asked %d", result, last, len(a.asked))
	}

	for _, name := range []string{"..", ".", "", "a/b"} {
		opts := removeOpts(src, name)
		opts.Ask = a.ask
		if _, err := Remove(context.Background(), opts); !isCode(err, CodeInvalidName) {
			t.Fatalf("name %q: %v", name, err)
		}
	}
}

func TestRemoveFailures(t *testing.T) {
	if runtime.GOOS == "windows" || os.Geteuid() == 0 {
		t.Skip("needs Unix permissions and a non-root user")
	}
	src, _ := dirs(t)
	write(t, filepath.Join(src, "tree", "locked", "x.txt"), "x", time.Time{})
	write(t, filepath.Join(src, "tree", "ok.txt"), "o", time.Time{})
	locked := filepath.Join(src, "tree", "locked")
	os.Chmod(locked, 0o555)
	defer os.Chmod(locked, 0o755)

	// Skipped: the rest goes; folders holding the skipped file stay.
	a := &asker{answers: []Answer{{Action: Skip}}}
	opts := removeOpts(src, "tree")
	opts.Ask = a.ask
	result, err := Remove(context.Background(), opts)
	if err != nil {
		t.Fatal(err)
	}
	if len(a.asked) != 1 || a.asked[0].Kind != Failed || a.asked[0].Src != filepath.Join(locked, "x.txt") {
		t.Fatalf("asked %+v", a.asked)
	}
	if got := strings.Join(tree(t, src), "|"); got != "tree/|tree/locked/|tree/locked/x.txt" {
		t.Fatalf("left %s", got)
	}
	if result.Errors != 1 || result.Files != 1 {
		t.Fatalf("result %+v", result)
	}

	// Retry after the problem is fixed.
	a = &asker{answers: []Answer{{Action: Retry}}}
	opts.Ask = func(ctx context.Context, q Question) (Answer, error) {
		os.Chmod(locked, 0o755)
		return a.ask(ctx, q)
	}
	if _, err := Remove(context.Background(), opts); err != nil {
		t.Fatal(err)
	}
	if got := tree(t, src); len(got) != 0 {
		t.Fatalf("left %v", got)
	}
}

func TestMakeDir(t *testing.T) {
	root, _ := dirs(t)
	if err := MakeDir(vfs.Local{}, filepath.Join(root, "a", "b", "c")); err != nil {
		t.Fatal(err)
	}
	if info, err := os.Stat(filepath.Join(root, "a", "b", "c")); err != nil || !info.IsDir() {
		t.Fatalf("not created: %v", err)
	}
	if err := MakeDir(vfs.Local{}, filepath.Join(root, "a", "b")); !isCode(err, CodeExists) {
		t.Fatalf("existing: %v", err)
	}
	write(t, filepath.Join(root, "file"), "f", time.Time{})
	if err := MakeDir(vfs.Local{}, filepath.Join(root, "file", "x")); !isCode(err, CodeFailed) {
		t.Fatalf("below a file: %v", err)
	}
}

func isCode(err error, code string) bool {
	var te *Error
	return errors.As(err, &te) && te.Code == code
}
