// SPDX-License-Identifier: MPL-2.0

package localfs

import (
	"context"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"runtime"
	"sort"
	"testing"
)

func collect(t *testing.T, ctx context.Context, dir string, opts ListOptions) ([]Entry, []int, error) {
	t.Helper()
	var entries []Entry
	var pages []int
	startedCalled := false
	n, err := List(ctx, dir, opts,
		func() error { startedCalled = true; return nil },
		func(page []Entry) error {
			if !startedCalled {
				t.Fatal("page before started")
			}
			pages = append(pages, len(page))
			entries = append(entries, page...)
			return nil
		})
	if n != len(entries) {
		t.Fatalf("List returned %d, delivered %d", n, len(entries))
	}
	return entries, pages, err
}

func TestListPagesAndTypes(t *testing.T) {
	dir := t.TempDir()
	for i := range 25 {
		if err := os.WriteFile(filepath.Join(dir, fmt.Sprintf("f%02d", i)), []byte("abc"), 0o644); err != nil {
			t.Fatal(err)
		}
	}
	if err := os.Mkdir(filepath.Join(dir, "sub"), 0o755); err != nil {
		t.Fatal(err)
	}
	withLinks := runtime.GOOS != "windows"
	if withLinks {
		if err := os.Symlink("sub", filepath.Join(dir, "link-to-sub")); err != nil {
			t.Fatal(err)
		}
		if err := os.Symlink("missing", filepath.Join(dir, "broken")); err != nil {
			t.Fatal(err)
		}
	}

	entries, pages, err := collect(t, context.Background(), dir, ListOptions{FirstPageSize: 3, PageSize: 10})
	if err != nil {
		t.Fatal(err)
	}
	if len(pages) < 3 || pages[0] != 3 {
		t.Fatalf("pages = %v, want a first page of 3 and more pages", pages)
	}

	byName := map[string]Entry{}
	for _, e := range entries {
		byName[e.Name] = e
	}
	want := 26
	if withLinks {
		want = 28
	}
	if len(byName) != want {
		names := make([]string, 0, len(byName))
		for n := range byName {
			names = append(names, n)
		}
		sort.Strings(names)
		t.Fatalf("got %d entries %v, want %d", len(byName), names, want)
	}
	if e := byName["f00"]; e.Type != TypeFile || e.Size != 3 || e.ModUnixMs == 0 {
		t.Fatalf("f00 = %+v", e)
	}
	if e := byName["sub"]; e.Type != TypeDirectory || e.Size != 0 {
		t.Fatalf("sub = %+v", e)
	}
	if withLinks {
		if e := byName["link-to-sub"]; e.Type != TypeSymlink || e.TargetType != TypeDirectory {
			t.Fatalf("link-to-sub = %+v", e)
		}
		if e := byName["broken"]; e.Type != TypeSymlink || e.TargetType != TypeUnknown {
			t.Fatalf("broken = %+v", e)
		}
	}
}

func TestListEmptyFolder(t *testing.T) {
	entries, pages, err := collect(t, context.Background(), t.TempDir(), DefaultListOptions)
	if err != nil || len(entries) != 0 || len(pages) != 0 {
		t.Fatalf("entries=%d pages=%d err=%v", len(entries), len(pages), err)
	}
}

func TestListErrors(t *testing.T) {
	dir := t.TempDir()
	file := filepath.Join(dir, "file")
	if err := os.WriteFile(file, nil, 0o644); err != nil {
		t.Fatal(err)
	}
	cancelled, cancel := context.WithCancel(context.Background())
	cancel()
	for name, tc := range map[string]struct {
		ctx  context.Context
		path string
		code string
	}{
		"missing":   {context.Background(), filepath.Join(dir, "missing"), CodeNotFound},
		"not dir":   {context.Background(), file, CodeNotADirectory},
		"cancelled": {cancelled, dir, CodeCancelled},
	} {
		t.Run(name, func(t *testing.T) {
			_, _, err := collect(t, tc.ctx, tc.path, DefaultListOptions)
			var le *Error
			if !errors.As(err, &le) || le.Code != tc.code {
				t.Fatalf("got %v, want code %q", err, tc.code)
			}
		})
	}
}

func TestListStopsWhenCancelledBetweenPages(t *testing.T) {
	dir := t.TempDir()
	for i := range 50 {
		if err := os.WriteFile(filepath.Join(dir, fmt.Sprint(i)), nil, 0o644); err != nil {
			t.Fatal(err)
		}
	}
	ctx, cancel := context.WithCancel(context.Background())
	pages := 0
	_, err := List(ctx, dir, ListOptions{FirstPageSize: 5, PageSize: 5},
		func() error { return nil },
		func([]Entry) error { pages++; cancel(); return nil })
	var le *Error
	if !errors.As(err, &le) || le.Code != CodeCancelled {
		t.Fatalf("got %v, want cancelled", err)
	}
	if pages != 1 {
		t.Fatalf("got %d pages after cancel, want 1", pages)
	}
}

func TestResolve(t *testing.T) {
	dir := t.TempDir()
	if got, err := Resolve(dir, ".."); err != nil || got != filepath.Dir(dir) {
		t.Fatalf("Resolve(dir, ..) = %q, %v", got, err)
	}
	if home, err := os.UserHomeDir(); err == nil {
		if got, _ := Resolve("", ""); got != home {
			t.Fatalf("Resolve(\"\", \"\") = %q, want %q", got, home)
		}
	}
	root := filepath.VolumeName(dir) + string(filepath.Separator)
	if HasParent(root) || !HasParent(dir) {
		t.Fatalf("HasParent wrong for %q or %q", root, dir)
	}
}
