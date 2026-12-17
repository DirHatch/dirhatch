// SPDX-License-Identifier: MPL-2.0

//go:build unix

package vfs

import (
	"os"
	"path/filepath"
	"testing"
)

// Another user swaps a folder that a job works in for a link to a folder of
// the user's: the job must not change anything there.
func TestTreeDoesNotFollowSwappedFolders(t *testing.T) {
	dir, err := filepath.EvalSymlinks(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	victim, src := filepath.Join(dir, "victim"), filepath.Join(dir, "src")
	for _, p := range []string{victim, filepath.Join(src, "a")} {
		if err := os.MkdirAll(p, 0o755); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(filepath.Join(p, "file"), []byte("x"), 0o644); err != nil {
			t.Fatal(err)
		}
	}
	swap := func() {
		t.Helper()
		if err := os.Rename(filepath.Join(src, "a"), filepath.Join(src, "a.old")); err != nil {
			t.Fatal(err)
		}
		if err := os.Symlink(victim, filepath.Join(src, "a")); err != nil {
			t.Fatal(err)
		}
	}

	// Swapped after the job opened the folder: it goes on in that folder.
	tree, done := NewTree(src)
	defer done()
	if _, err := tree.ReadDir(filepath.Join(src, "a")); err != nil {
		t.Fatal(err)
	}
	swap()
	if err := tree.Remove(filepath.Join(src, "a", "file")); err != nil {
		t.Fatal(err)
	}
	if _, err := os.Stat(filepath.Join(src, "a.old", "file")); err == nil {
		t.Fatal("not removed from the folder the job opened")
	}

	// Swapped before: the job does not go through the link.
	tree2, done2 := NewTree(src)
	defer done2()
	if err := tree2.Remove(filepath.Join(src, "a", "file")); err == nil {
		t.Fatal("removed through the link")
	}
	if _, err := tree2.Open(filepath.Join(src, "a", "file")); err == nil {
		t.Fatal("opened through the link")
	}
	if w, err := tree2.Create(filepath.Join(src, "a", "new"), 0o644); err == nil {
		w.Close()
		t.Fatal("created through the link")
	}
	if _, err := os.Stat(filepath.Join(victim, "file")); err != nil {
		t.Fatalf("the other folder was changed: %v", err)
	}
}
