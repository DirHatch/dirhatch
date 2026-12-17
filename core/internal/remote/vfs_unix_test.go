// SPDX-License-Identifier: MPL-2.0

//go:build unix

package remote

import (
	"io"
	"os"
	"path/filepath"
	"syscall"
	"testing"

	"github.com/DirHatch/dirhatch/core/internal/testsshd"
)

// A new file on a server is never open to more users than its mode allows,
// also not while it is written.
func TestCreateKeepsFilePrivate(t *testing.T) {
	// The test server creates files with 0644 and this umask.
	defer syscall.Umask(syscall.Umask(0o022))
	root, err := filepath.EvalSymlinks(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	server := startServer(t, testsshd.Options{Password: "secret", Root: root})
	e := newEnv(t, map[string]*testsshd.Server{"test": server}, "")
	e.trust(t, server, server.HostKey.PublicKey())
	c, err := connect(t, e, "test", &scripted{answers: map[PromptKind][]string{PromptPassword: {"secret"}}})
	if err != nil {
		t.Fatal(err)
	}
	for _, tc := range []struct {
		name string
		perm os.FileMode
	}{{"public.txt", 0o666}, {"secret.txt", 0o600}} {
		dir := filepath.Join(root, tc.name+".d")
		if err := os.Mkdir(dir, 0o755); err != nil {
			t.Fatal(err)
		}
		p := filepath.Join(dir, tc.name)
		w, err := c.FS().Create(p, tc.perm)
		if err != nil {
			t.Fatal(err)
		}
		entries, _ := os.ReadDir(dir)
		for _, entry := range entries {
			info, err := os.Lstat(filepath.Join(dir, entry.Name()))
			if err == nil && info.Mode().Perm()&^tc.perm&^0o700 != 0 {
				t.Errorf("%s: %s has mode %v while it is written", tc.name, entry.Name(), info.Mode())
			}
		}
		// It had the server's mode for a moment: not where others can open it.
		if _, err := os.Lstat(p); (err == nil) != (tc.perm == 0o666) {
			t.Errorf("%s: at its place while it is written: %v", tc.name, err == nil)
		}
		if _, err := io.WriteString(w, "data"); err != nil {
			t.Fatal(err)
		}
		if err := w.Close(); err != nil {
			t.Fatal(err)
		}
		if got, err := os.ReadFile(p); err != nil || string(got) != "data" {
			t.Fatalf("%s: %q, %v", tc.name, got, err)
		}
		if entries, _ := os.ReadDir(dir); len(entries) != 1 {
			t.Fatalf("%s: left behind %v", tc.name, entries)
		}
	}
	if info, _ := os.Stat(filepath.Join(root, "secret.txt.d", "secret.txt")); info == nil || info.Mode().Perm() != 0o600 {
		t.Fatalf("secret.txt: %v", info)
	}
}
