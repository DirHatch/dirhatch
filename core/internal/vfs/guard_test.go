// SPDX-License-Identifier: MPL-2.0

//go:build unix

package vfs

import (
	"errors"
	"os"
	"path/filepath"
	"testing"
)

// unsafeAt returns the folder that makes p unsafe, or "".
func unsafeAt(t *testing.T, g *Guard, p string) string {
	t.Helper()
	err := g.Check(p)
	var unsafe *UnsafeError
	if errors.As(err, &unsafe) && unsafe.Err == nil {
		return unsafe.Path
	}
	if err != nil {
		t.Fatalf("%s: %v", p, err)
	}
	return ""
}

func TestGuard(t *testing.T) {
	dir, err := filepath.EvalSymlinks(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	path := func(name string) string { return filepath.Join(dir, filepath.FromSlash(name)) }
	mkdir := func(name string, mode os.FileMode) {
		t.Helper()
		if err := os.Mkdir(path(name), 0o700); err != nil {
			t.Fatal(err)
		}
		if err := os.Chmod(path(name), mode); err != nil {
			t.Fatal(err)
		}
	}
	mkdir("own", 0o755)
	mkdir("open", 0o777)
	mkdir("open/sub", 0o755)
	mkdir("open/sub/deeper", 0o777)
	mkdir("open/sub/deeper/last", 0o755)
	mkdir("sticky", 0o777|os.ModeSticky)
	mkdir("sticky/mine", 0o755)
	if err := os.Symlink(path("open"), path("link")); err != nil {
		t.Fatal(err)
	}

	me := uint32(os.Getuid())
	g := NewGuard(Local{}, 0, me)
	for name, want := range map[string]string{
		"own":         "",
		"open":        "",
		"open/sub":    "open/sub",
		"sticky/mine": "",
		// Anybody can create it, for example as a link.
		"sticky/new": "sticky/new",
		// The link cannot change, but the folder it leads to can.
		"link":     "",
		"link/sub": "link/sub",
	} {
		if want != "" {
			want = path(want)
		}
		if got := unsafeAt(t, g, path(name)); got != want {
			t.Errorf("%s: unsafe at %q, want %q", name, got, want)
		}
	}

	// Once accepted, the folders below it are checked on their own.
	g.Accept(g.Check(path("open/sub/deeper/last")))
	if got := unsafeAt(t, g, path("open/sub/deeper/last")); got != path("open/sub/deeper/last") {
		t.Fatalf("after accepting open/sub: unsafe at %q", got)
	}
	g.AcceptAll()
	if got := unsafeAt(t, g, path("open/sub")); got != "" {
		t.Fatalf("after accepting all: unsafe at %q", got)
	}

	if unsafeAt(t, NewGuard(Local{}, 0, me+1), path("own")) == "" {
		t.Fatal("a folder of an untrusted user is safe")
	}
}
