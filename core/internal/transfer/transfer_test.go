// SPDX-License-Identifier: MPL-2.0

package transfer

import (
	"bytes"
	"context"
	"errors"
	"os"
	"path/filepath"
	"runtime"
	"sort"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/DirHatch/dirhatch/core/internal/vfs"
)

// asker answers questions from a script and records them.
type asker struct {
	mu      sync.Mutex
	answers []Answer
	asked   []Question
}

func (a *asker) ask(_ context.Context, q Question) (Answer, error) {
	a.mu.Lock()
	defer a.mu.Unlock()
	a.asked = append(a.asked, q)
	if len(a.answers) == 0 {
		return Answer{}, ErrCancelled
	}
	answer := a.answers[0]
	a.answers = a.answers[1:]
	return answer, nil
}

func write(t *testing.T, path, data string, mtime time.Time) {
	t.Helper()
	if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(path, []byte(data), 0o644); err != nil {
		t.Fatal(err)
	}
	if !mtime.IsZero() {
		os.Chtimes(path, mtime, mtime)
	}
}

func read(t *testing.T, path string) string {
	t.Helper()
	data, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	return string(data)
}

// tree lists the entries below dir, with link targets.
func tree(t *testing.T, dir string) []string {
	t.Helper()
	var out []string
	filepath.Walk(dir, func(p string, info os.FileInfo, err error) error {
		if err != nil || p == dir {
			return err
		}
		rel, _ := filepath.Rel(dir, p)
		rel = filepath.ToSlash(rel)
		switch {
		case info.Mode()&os.ModeSymlink != 0:
			target, _ := os.Readlink(p)
			rel += " -> " + target
		case info.IsDir():
			rel += "/"
		}
		out = append(out, rel)
		return nil
	})
	sort.Strings(out)
	return out
}

func local(src, dest string, names ...string) Options {
	return Options{Src: vfs.Local{}, SrcDir: src, Names: names, Dst: vfs.Local{}, Dest: dest, SameFS: true}
}

func run(t *testing.T, opts Options) (Result, Progress, *asker) {
	t.Helper()
	a := &asker{}
	if opts.Ask == nil {
		opts.Ask = a.ask
	}
	var last Progress
	opts.Progress = func(p Progress) { last = p }
	result, err := Run(context.Background(), opts)
	if err != nil {
		t.Fatal(err)
	}
	return result, last, a
}

func dirs(t *testing.T) (string, string) {
	t.Helper()
	root, err := filepath.EvalSymlinks(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	src, dst := filepath.Join(root, "src"), filepath.Join(root, "dst")
	os.Mkdir(src, 0o755)
	os.Mkdir(dst, 0o755)
	return src, dst
}

func TestCopiesTreeWithModesTimesAndLinks(t *testing.T) {
	src, dst := dirs(t)
	old := time.Date(2020, 5, 6, 7, 8, 9, 0, time.UTC)
	write(t, filepath.Join(src, "dir", "a.txt"), "alpha", old)
	write(t, filepath.Join(src, "dir", "sub", "b.txt"), strings.Repeat("b", 3<<20), time.Time{})
	write(t, filepath.Join(src, "run.sh"), "#!/bin/sh\n", time.Time{})
	os.Chmod(filepath.Join(src, "run.sh"), 0o751)
	links := runtime.GOOS != "windows"
	if links {
		os.Symlink("dir/a.txt", filepath.Join(src, "link"))
	}
	os.Chtimes(filepath.Join(src, "dir"), old, old)

	names := []string{"dir", "run.sh"}
	if links {
		names = append(names, "link")
	}
	result, progress, a := run(t, local(src, dst, names...))
	if len(a.asked) != 0 {
		t.Fatalf("questions %v", a.asked)
	}
	want := []string{"dir/", "dir/a.txt", "dir/sub/", "dir/sub/b.txt", "run.sh"}
	if links {
		want = append(want, "link -> dir/a.txt")
		sort.Strings(want)
	}
	if got := tree(t, dst); strings.Join(got, "|") != strings.Join(want, "|") {
		t.Fatalf("copied %v, want %v", got, want)
	}
	if read(t, filepath.Join(dst, "dir", "sub", "b.txt")) != strings.Repeat("b", 3<<20) {
		t.Fatal("content differs")
	}
	info, _ := os.Stat(filepath.Join(dst, "dir", "a.txt"))
	if !info.ModTime().Equal(old) {
		t.Fatalf("mtime %v, want %v", info.ModTime(), old)
	}
	if info, _ := os.Stat(filepath.Join(dst, "dir")); !info.ModTime().Equal(old) {
		t.Fatalf("folder mtime %v, want %v", info.ModTime(), old)
	}
	if runtime.GOOS != "windows" {
		if info, _ := os.Stat(filepath.Join(dst, "run.sh")); info.Mode().Perm() != 0o751 {
			t.Fatalf("mode %v", info.Mode())
		}
	}
	files := int64(len(names) + 1) // a.txt, b.txt, run.sh, link
	if result.Files != files || progress.FilesDone != files || progress.FilesTotal != files ||
		progress.BytesDone != progress.BytesTotal || progress.BytesTotal != int64(5+3<<20+10) {
		t.Fatalf("result %+v, progress %+v", result, progress)
	}
	// The source is still there.
	if len(tree(t, src)) == 0 {
		t.Fatal("source removed")
	}
}

func TestDestinationForms(t *testing.T) {
	src, dst := dirs(t)
	write(t, filepath.Join(src, "a.txt"), "a", time.Time{})
	write(t, filepath.Join(src, "b.txt"), "b", time.Time{})

	// One entry to a name that does not exist: a copy with that name.
	run(t, local(src, filepath.Join(dst, "renamed.txt"), "a.txt"))
	// Several entries to a missing folder: the folder is created.
	run(t, local(src, filepath.Join(dst, "new"), "a.txt", "b.txt"))
	want := []string{"new/", "new/a.txt", "new/b.txt", "renamed.txt"}
	if got := tree(t, dst); strings.Join(got, "|") != strings.Join(want, "|") {
		t.Fatalf("got %v, want %v", got, want)
	}

	for _, tc := range []struct {
		opts Options
		code string
	}{
		{local(src, filepath.Join(dst, "renamed.txt"), "a.txt", "b.txt"), CodeNotFolder},
		{local(src, src, "a.txt"), CodeSameFile},
		{local(filepath.Dir(src), src, "src"), CodeIntoItself},
		{local(filepath.Dir(src), filepath.Join(src, "deeper"), "src"), CodeIntoItself},
	} {
		tc.opts.Ask = (&asker{}).ask
		_, err := Run(context.Background(), tc.opts)
		var te *Error
		if !errors.As(err, &te) || te.Code != tc.code {
			t.Fatalf("error %v, want code %s", err, tc.code)
		}
	}
}

func TestExistingFiles(t *testing.T) {
	older := time.Now().Add(-time.Hour)
	newer := time.Now()
	setup := func(t *testing.T) (string, string) {
		src, dst := dirs(t)
		write(t, filepath.Join(src, "a.txt"), "new a", newer)
		write(t, filepath.Join(src, "b.txt"), "new b", older)
		write(t, filepath.Join(src, "c.txt"), "new c", time.Time{})
		write(t, filepath.Join(dst, "a.txt"), "old a", older)
		write(t, filepath.Join(dst, "b.txt"), "old b", newer)
		return src, dst
	}
	contents := func(t *testing.T, dst string) string {
		var out []string
		for _, e := range tree(t, dst) {
			out = append(out, e+"="+read(t, filepath.Join(dst, e)))
		}
		return strings.Join(out, " ")
	}

	for _, tc := range []struct {
		name    string
		answers []Answer
		asked   int
		want    string
		skipped int64
	}{
		{"skip each", []Answer{{Action: Skip}, {Action: Skip}}, 2,
			"a.txt=old a b.txt=old b c.txt=new c", 2},
		{"overwrite all", []Answer{{Action: Overwrite, All: true}}, 1,
			"a.txt=new a b.txt=new b c.txt=new c", 0},
		{"overwrite if newer, all", []Answer{{Action: OverwriteIfNewer, All: true}}, 1,
			"a.txt=new a b.txt=old b c.txt=new c", 1},
		{"rename", []Answer{{Action: Rename, NewName: "a2.txt"}, {Action: Skip}}, 2,
			"a.txt=old a a2.txt=new a b.txt=old b c.txt=new c", 1},
		{"rename all", []Answer{{Action: Rename, All: true}}, 1,
			"a (2).txt=new a a.txt=old a b (2).txt=new b b.txt=old b c.txt=new c", 0},
	} {
		t.Run(tc.name, func(t *testing.T) {
			src, dst := setup(t)
			a := &asker{answers: tc.answers}
			opts := local(src, dst, "a.txt", "b.txt", "c.txt")
			opts.Ask = a.ask
			result, progress, _ := run(t, opts)
			if len(a.asked) != tc.asked {
				t.Fatalf("asked %d questions, want %d", len(a.asked), tc.asked)
			}
			q := a.asked[0]
			if q.Kind != Exists || q.Src != filepath.Join(src, "a.txt") || q.DstInfo.Size() != 5 {
				t.Fatalf("question %+v", q)
			}
			if got := contents(t, dst); got != tc.want {
				t.Fatalf("got %s\nwant %s", got, tc.want)
			}
			if result.Skipped != tc.skipped || progress.FilesDone != 3 || progress.BytesDone != 15 {
				t.Fatalf("result %+v, progress %+v", result, progress)
			}
		})
	}

	t.Run("cancel", func(t *testing.T) {
		src, dst := setup(t)
		_, err := Run(context.Background(), Options{Src: vfs.Local{}, SrcDir: src,
			Names: []string{"a.txt"}, Dst: vfs.Local{}, Dest: dst, SameFS: true, Ask: (&asker{}).ask})
		var te *Error
		if !errors.As(err, &te) || te.Code != CodeCancelled {
			t.Fatalf("error %v", err)
		}
		if read(t, filepath.Join(dst, "a.txt")) != "old a" {
			t.Fatal("overwritten")
		}
	})
}

func TestMove(t *testing.T) {
	src, dst := dirs(t)
	write(t, filepath.Join(src, "dir", "x.txt"), "x", time.Time{})
	write(t, filepath.Join(src, "f.txt"), "f", time.Time{})
	opts := local(src, dst, "dir", "f.txt")
	opts.Move = true
	result, _, _ := run(t, opts)
	if got := tree(t, src); len(got) != 0 {
		t.Fatalf("left in source: %v", got)
	}
	if got := strings.Join(tree(t, dst), "|"); got != "dir/|dir/x.txt|f.txt" {
		t.Fatalf("moved: %s", got)
	}
	// Renamed, not copied.
	if result.Bytes != 0 || result.Files != 2 {
		t.Fatalf("result %+v", result)
	}

	// Into an existing folder: merged by copying; a skipped file stays.
	write(t, filepath.Join(src, "dir", "x.txt"), "x2", time.Time{})
	write(t, filepath.Join(src, "dir", "y.txt"), "y", time.Time{})
	a := &asker{answers: []Answer{{Action: Skip}}}
	opts.Names, opts.Ask = []string{"dir"}, a.ask
	run(t, opts)
	if got := strings.Join(tree(t, src), "|"); got != "dir/|dir/x.txt" {
		t.Fatalf("left in source: %s", got)
	}
	if read(t, filepath.Join(dst, "dir", "y.txt")) != "y" || read(t, filepath.Join(dst, "dir", "x.txt")) != "x" {
		t.Fatal("wrong merge")
	}

	// To another file system: copied, then removed.
	src2, dst2 := dirs(t)
	write(t, filepath.Join(src2, "dir", "z.txt"), "z", time.Time{})
	opts = local(src2, dst2, "dir")
	opts.Move, opts.SameFS = true, false
	result, _, _ = run(t, opts)
	if len(tree(t, src2)) != 0 || read(t, filepath.Join(dst2, "dir", "z.txt")) != "z" || result.Bytes != 1 {
		t.Fatalf("result %+v, source %v", result, tree(t, src2))
	}
}

func TestCancelAndPause(t *testing.T) {
	src, dst := dirs(t)
	big := bytes.Repeat([]byte("0123456789abcdef"), 4<<20) // 64 MiB
	if err := os.WriteFile(filepath.Join(src, "big"), big, 0o644); err != nil {
		t.Fatal(err)
	}
	write(t, filepath.Join(dst, "big"), "keep me", time.Time{})

	// Cancelled halfway through overwriting: the old file stays, and no
	// temporary file is left.
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	old := ProgressInterval
	ProgressInterval = 0
	defer func() { ProgressInterval = old }()
	opts := local(src, dst, "big")
	opts.Ask = (&asker{answers: []Answer{{Action: Overwrite}}}).ask
	opts.Progress = func(p Progress) {
		if p.BytesDone > 8<<20 {
			cancel()
		}
	}
	_, err := Run(ctx, opts)
	var te *Error
	if !errors.As(err, &te) || te.Code != CodeCancelled {
		t.Fatalf("error %v", err)
	}
	if got := tree(t, dst); len(got) != 1 || read(t, filepath.Join(dst, "big")) != "keep me" {
		t.Fatalf("destination %v", got)
	}

	// Paused: nothing moves until resumed.
	gate := &Gate{}
	gate.SetPaused(true)
	var mu sync.Mutex
	var last Progress
	opts = local(src, filepath.Join(dst, "big2"), "big")
	opts.Ask, opts.Pause = (&asker{}).ask, gate
	opts.Progress = func(p Progress) { mu.Lock(); last = p; mu.Unlock() }
	done := make(chan error, 1)
	go func() { _, err := Run(context.Background(), opts); done <- err }()
	time.Sleep(300 * time.Millisecond)
	mu.Lock()
	paused := last
	mu.Unlock()
	if paused.BytesDone != 0 || paused.BytesTotal != int64(len(big)) {
		t.Fatalf("progress while paused %+v", paused)
	}
	select {
	case <-done:
		t.Fatal("finished while paused")
	default:
	}
	gate.SetPaused(false)
	if err := <-done; err != nil {
		t.Fatal(err)
	}
	if info, _ := os.Stat(filepath.Join(dst, "big2")); info.Size() != int64(len(big)) {
		t.Fatal("not copied")
	}
}

func TestFailedEntries(t *testing.T) {
	if runtime.GOOS == "windows" || os.Geteuid() == 0 {
		t.Skip("needs Unix permissions and a non-root user")
	}
	src, dst := dirs(t)
	write(t, filepath.Join(src, "locked.txt"), "l", time.Time{})
	write(t, filepath.Join(src, "ok.txt"), "o", time.Time{})
	os.Chmod(filepath.Join(src, "locked.txt"), 0)
	defer os.Chmod(filepath.Join(src, "locked.txt"), 0o644)

	// Skip: the rest is copied.
	a := &asker{answers: []Answer{{Action: Skip}}}
	opts := local(src, dst, "locked.txt", "ok.txt")
	opts.Ask = a.ask
	result, progress, _ := run(t, opts)
	if len(a.asked) != 1 || a.asked[0].Kind != Failed || a.asked[0].Err == nil {
		t.Fatalf("questions %+v", a.asked)
	}
	if result.Errors != 1 || result.Files != 1 || progress.FilesDone != 2 {
		t.Fatalf("result %+v progress %+v", result, progress)
	}

	// Retry after the problem is fixed.
	os.Remove(filepath.Join(dst, "ok.txt"))
	a = &asker{}
	a.answers = []Answer{{Action: Retry}}
	opts.Ask = func(ctx context.Context, q Question) (Answer, error) {
		os.Chmod(filepath.Join(src, "locked.txt"), 0o644)
		return a.ask(ctx, q)
	}
	os.Chmod(filepath.Join(src, "locked.txt"), 0)
	result, _, _ = run(t, opts)
	// The copy has the mode the source had when it was read.
	os.Chmod(filepath.Join(dst, "locked.txt"), 0o644)
	if result.Files != 2 || result.Errors != 0 || read(t, filepath.Join(dst, "locked.txt")) != "l" {
		t.Fatalf("result %+v", result)
	}
}

func TestRenameOnlyChangesCase(t *testing.T) {
	dir, _ := dirs(t)
	write(t, filepath.Join(dir, "a.txt"), "a", time.Time{})
	write(t, filepath.Join(dir, "sub", "x.txt"), "x", time.Time{})
	_, err := os.Stat(filepath.Join(dir, "A.TXT"))
	ignoresCase := err == nil

	// Copying as A.txt: on a disk that ignores case that is the file itself.
	opts := local(dir, filepath.Join(dir, "A.txt"), "a.txt")
	_, err = Run(context.Background(), opts)
	if ignoresCase {
		var te *Error
		if !errors.As(err, &te) || te.Code != CodeSameFile {
			t.Fatalf("copy onto itself: %v", err)
		}
	} else if err != nil || read(t, filepath.Join(dir, "A.txt")) != "a" {
		t.Fatalf("copy: %v", err)
	}
	os.Remove(filepath.Join(dir, "A.txt"))
	if ignoresCase {
		// The line above removed a.txt itself.
		write(t, filepath.Join(dir, "a.txt"), "a", time.Time{})
	}

	for _, tc := range [][2]string{{"a.txt", "A.txt"}, {"sub", "SUB"}} {
		opts := local(dir, filepath.Join(dir, tc[1]), tc[0])
		opts.Move = true
		run(t, opts)
	}
	if got := strings.Join(tree(t, dir), "|"); got != "A.txt|SUB/|SUB/x.txt" {
		t.Fatalf("after renames: %s", got)
	}
}

// hostile is a source that lists one more entry in the folder at, as a server
// that wants to write outside the destination would.
type hostile struct {
	vfs.Local
	at, name string
}

type namedInfo struct {
	os.FileInfo
	name string
}

func (i namedInfo) Name() string { return i.name }

func (h hostile) ReadDir(path string) ([]os.FileInfo, error) {
	infos, err := h.Local.ReadDir(path)
	if path == h.at {
		info, _ := os.Stat(path)
		infos = append(infos, namedInfo{info, h.name})
	}
	return infos, err
}

func TestRefusesNamesThatLeaveTheFolder(t *testing.T) {
	for _, name := range []string{"..", ".", "", "../x", "/"} {
		src, dst := dirs(t)
		write(t, filepath.Join(src, "secret.txt"), "outside the copied folder", time.Time{})
		write(t, filepath.Join(src, "loot", "ok.txt"), "ok", time.Time{})
		a := &asker{answers: []Answer{{Action: Skip}}}
		opts := local(src, dst, "loot")
		opts.Src, opts.SameFS, opts.Ask = hostile{at: filepath.Join(src, "loot"), name: name}, false, a.ask
		result, last, _ := run(t, opts)
		if got := strings.Join(tree(t, dst), "|"); got != "loot/|loot/ok.txt" {
			t.Fatalf("name %q: copied %s", name, got)
		}
		if result.Files != 1 || result.Errors != 1 || last.FilesDone != last.FilesTotal ||
			len(a.asked) != 1 || a.asked[0].Kind != Failed {
			t.Fatalf("name %q: result %+v, progress %+v, asked %+v", name, result, last, a.asked)
		}

		// Deleting does not leave the folder either.
		a = &asker{answers: []Answer{{Action: Skip}}}
		if _, err := Remove(context.Background(), Options{Src: opts.Src, SrcDir: src,
			Names: []string{"loot"}, Ask: a.ask}); err != nil {
			t.Fatal(err)
		}
		if got := strings.Join(tree(t, src), "|"); got != "loot/|secret.txt" || len(a.asked) != 1 {
			t.Fatalf("name %q: left %s, asked %d", name, got, len(a.asked))
		}

		// Nor does a name from the request.
		if _, err := Run(context.Background(), local(src, dst, name)); !isCode(err, CodeInvalidName) {
			t.Fatalf("name %q: %v", name, err)
		}
	}
}

// noColons is a destination that cannot have some names, like Windows.
type noColons struct{ vfs.Local }

func (noColons) CheckName(name string) error {
	if strings.Contains(name, ":") {
		return &vfs.NameError{Name: name}
	}
	return nil
}

func TestSkipsNamesTheDestinationCannotHave(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("the source cannot have the names either")
	}
	src, dst := dirs(t)
	write(t, filepath.Join(src, "a:b", "1.txt"), "one", time.Time{})
	write(t, filepath.Join(src, "d", "c:d", "2.txt"), "two", time.Time{})
	write(t, filepath.Join(src, "d", "ok.txt"), "ok", time.Time{})
	a := &asker{answers: []Answer{{Action: Retry}, {Action: Skip, All: true}}}
	opts := local(src, dst, "a:b", "d")
	opts.Dst, opts.SameFS, opts.Ask = noColons{}, false, a.ask
	result, last, _ := run(t, opts)
	if got := strings.Join(tree(t, dst), "|"); got != "d/|d/ok.txt" {
		t.Fatalf("copied %s", got)
	}
	if result.Files != 1 || result.Errors != 2 || len(a.asked) != 2 ||
		last.FilesDone != 3 || last.FilesTotal != 3 || last.BytesDone != last.BytesTotal {
		t.Fatalf("result %+v, progress %+v, asked %d", result, last, len(a.asked))
	}
}
