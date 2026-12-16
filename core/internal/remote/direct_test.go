// SPDX-License-Identifier: MPL-2.0

package remote

import (
	"bytes"
	"context"
	"crypto/ed25519"
	"crypto/rand"
	"errors"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
	"time"

	"golang.org/x/crypto/ssh"

	"github.com/DirHatch/dirhatch/core/internal/testsshd"
	"github.com/DirHatch/dirhatch/core/internal/transfer"
)

// hasRecentRsync reports whether the rsync the test servers run is 3.1+.
func hasRecentRsync() bool {
	out, err := exec.Command("rsync", "--version").Output()
	return err == nil && recentRsync(string(out))
}

// useOldScp makes the test servers look like they have OpenSSH 8.0: ssh -V
// says so, and scp uses the old protocol.
func useOldScp(t *testing.T) {
	t.Helper()
	ssh, _ := exec.LookPath("ssh")
	scp, err := exec.LookPath("scp")
	if err != nil {
		t.Skip("needs scp")
	}
	if out, _ := exec.Command(ssh, "-V").CombinedOutput(); !scpHasSFTP(string(out)) {
		t.Skip("scp here has no -O")
	}
	bin := t.TempDir()
	for name, script := range map[string]string{
		"ssh": "#!/bin/sh\n[ \"$1\" != -V ] || { echo OpenSSH_8.0p1 >&2; exit 0; }\nexec " + ssh + " \"$@\"\n",
		"scp": "#!/bin/sh\nexec " + scp + " -O \"$@\"\n",
	} {
		if err := os.WriteFile(filepath.Join(bin, name), []byte(script), 0o755); err != nil {
			t.Fatal(err)
		}
	}
	t.Setenv("PATH", bin+string(os.PathListSeparator)+os.Getenv("PATH"))
}

func TestScpHasSFTP(t *testing.T) {
	for version, want := range map[string]bool{
		"OpenSSH_10.5p1, LibreSSL 3.3.6": true, "OpenSSH_9.6p1 Ubuntu-3ubuntu13": true,
		"OpenSSH_8.7p1, OpenSSL 3.0.7": true, "OpenSSH_8.6p1": false, "OpenSSH_7.4p1": false,
		"Dropbear v2022.83": false, "": false,
	} {
		if got := scpHasSFTP(version); got != want {
			t.Errorf("%q: %v", version, got)
		}
	}
}

func TestDirectCopy(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("runs rsync or scp through the test servers' POSIX shells")
	}
	if _, err := exec.LookPath("ssh"); err != nil {
		t.Skip("needs the ssh client")
	}
	root, err := filepath.EvalSymlinks(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	_, priv, _ := ed25519.GenerateKey(rand.Reader)
	signer, _ := ssh.NewSignerFromKey(priv)
	socket := startAgent(t, priv)
	rootA, rootB := filepath.Join(root, "a"), filepath.Join(root, "b")
	os.MkdirAll(rootA, 0o755)
	os.MkdirAll(rootB, 0o755)
	keys := []ssh.PublicKey{signer.PublicKey()}
	a := startServer(t, testsshd.Options{AuthorizedKeys: keys, Root: rootA})
	b := startServer(t, testsshd.Options{AuthorizedKeys: keys, Root: rootB})
	// Accepts only a password: the agent's key cannot log in.
	locked := startServer(t, testsshd.Options{Password: "secret", Root: rootB})
	e := newEnv(t, map[string]*testsshd.Server{"a": a, "b": b, "locked": locked},
		"  IdentityAgent "+socket+"\n  IdentitiesOnly no\n")
	for _, s := range []*testsshd.Server{a, b, locked} {
		e.trust(t, s, s.HostKey.PublicKey())
	}
	open := func(alias string) *Connection {
		c, err := connect(t, e, alias, &scripted{answers: map[PromptKind][]string{PromptPassword: {"secret"}}})
		if err != nil {
			t.Fatal(err)
		}
		return c
	}
	ca, cb := open("a"), open("b")

	src := filepath.Join(rootA, "src")
	big := bytes.Repeat([]byte("direct!"), 1<<20)
	old := time.Date(2022, 2, 3, 4, 5, 6, 0, time.UTC)
	os.MkdirAll(filepath.Join(src, "dir with space", "sub"), 0o755)
	os.WriteFile(filepath.Join(src, "dir with space", "big.bin"), big, 0o640)
	os.WriteFile(filepath.Join(src, "dir with space", "sub", "s.txt"), []byte("s"), 0o644)
	os.WriteFile(filepath.Join(src, "one.txt"), []byte("one"), 0o600)
	os.Chtimes(filepath.Join(src, "dir with space", "big.bin"), old, old)

	for _, mode := range []string{"rsync", "scp", "old scp"} {
		t.Run(mode, func(t *testing.T) {
			tool := mode
			if mode == "old scp" {
				tool = "scp"
				useOldScp(t)
			}
			if tool == "rsync" && !hasRecentRsync() {
				t.Skip("needs rsync 3.1 or newer")
			}
			// No shell may run the command in the folder name.
			dest := filepath.Join(rootB, mode+" $(touch injected) `touch injected` it's dest")
			var asked []transfer.Question
			var last transfer.Progress
			answer := transfer.Overwrite
			opts := DirectOptions{
				SrcDir: src, Names: []string{"dir with space", "one.txt"}, Dest: dest, Tool: tool,
				Ask: func(_ context.Context, q transfer.Question) (transfer.Answer, error) {
					asked = append(asked, q)
					return transfer.Answer{Action: answer, All: true}, nil
				},
				Progress: func(p transfer.Progress) { last = p },
			}
			result, err := ca.DirectCopy(context.Background(), cb, opts)
			if err != nil {
				t.Fatal(err)
			}
			for _, dir := range []string{rootA, rootB, src, "."} {
				if _, err := os.Stat(filepath.Join(dir, "injected")); err == nil {
					t.Fatalf("the folder name ran a command in %s", dir)
				}
			}
			got, _ := os.ReadFile(filepath.Join(dest, "dir with space", "big.bin"))
			if !bytes.Equal(got, big) {
				t.Fatal("big.bin differs")
			}
			info, _ := os.Stat(filepath.Join(dest, "dir with space", "big.bin"))
			if !info.ModTime().Equal(old) || info.Mode().Perm() != 0o640 {
				t.Fatalf("mtime %v, mode %v", info.ModTime(), info.Mode())
			}
			if data, _ := os.ReadFile(filepath.Join(dest, "one.txt")); string(data) != "one" {
				t.Fatalf("one.txt %q", data)
			}
			if !last.Direct || last.Method != tool || last.FilesTotal != 3 || last.FilesDone != 3 ||
				last.BytesDone != last.BytesTotal || result.Files != 3 || len(asked) != 0 {
				t.Fatalf("progress %+v, result %+v, asked %d", last, result, len(asked))
			}
			// The pinned known_hosts file is gone; the server's own was not
			// touched.
			if entries, _ := os.ReadDir(filepath.Join(rootA, ".cache", "dirhatch")); len(entries) != 0 {
				t.Fatalf("left on the source server: %v", entries)
			}
			if _, err := os.Stat(filepath.Join(rootA, ".ssh")); !errors.Is(err, os.ErrNotExist) {
				t.Fatal("the source server's ~/.ssh was changed")
			}

			// Existing entries: one question for the whole copy.
			os.WriteFile(filepath.Join(dest, "one.txt"), []byte("changed"), 0o600)
			if tool == "rsync" {
				answer = transfer.Skip
			}
			if _, err := ca.DirectCopy(context.Background(), cb, opts); err != nil {
				t.Fatal(err)
			}
			if len(asked) != 1 || !asked[0].Direct || asked[0].OverwriteOnly != (tool == "scp") {
				t.Fatalf("asked %+v", asked)
			}
			want := "one"
			if tool == "rsync" {
				want = "changed" // skipped
			}
			if data, _ := os.ReadFile(filepath.Join(dest, "one.txt")); string(data) != want {
				t.Fatalf("one.txt %q, want %q", data, want)
			}

			// A move, under a new name.
			moveSrc := filepath.Join(rootA, mode+" move")
			os.MkdirAll(filepath.Join(moveSrc, "m", "deep"), 0o755)
			os.WriteFile(filepath.Join(moveSrc, "m", "deep", "x"), []byte("x"), 0o644)
			_, err = ca.DirectCopy(context.Background(), cb, DirectOptions{
				SrcDir: moveSrc, Names: []string{"m"}, Dest: filepath.Join(rootB, mode+" moved"),
				Move: true, Tool: tool, Ask: opts.Ask,
			})
			if err != nil {
				t.Fatal(err)
			}
			if data, _ := os.ReadFile(filepath.Join(rootB, mode+" moved", "deep", "x")); string(data) != "x" {
				t.Fatalf("moved x %q", data)
			}
			if entries, _ := os.ReadDir(moveSrc); len(entries) != 0 {
				t.Fatalf("left in the source: %v", entries)
			}
		})
	}

	// The source server cannot log in: a clear error.
	cl := open("locked")
	_, err = ca.DirectCopy(context.Background(), cl, DirectOptions{
		SrcDir: src, Names: []string{"one.txt"}, Dest: filepath.Join(rootB, "never"), Tool: "scp",
		Ask: func(context.Context, transfer.Question) (transfer.Answer, error) {
			return transfer.Answer{}, transfer.ErrCancelled
		},
	})
	var te *transfer.Error
	if !errors.As(err, &te) || te.Code != CodeDirectFailed || !strings.Contains(err.Error(), "could not log in") {
		t.Fatalf("error %v", err)
	}
}
