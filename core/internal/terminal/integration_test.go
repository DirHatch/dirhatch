// SPDX-License-Identifier: MPL-2.0

package terminal

import (
	"context"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
)

// encode percent-encodes a path like the shell hooks do.
func encode(p string) string {
	var b strings.Builder
	for _, c := range []byte(p) {
		switch {
		case c >= 'a' && c <= 'z', c >= 'A' && c <= 'Z', c >= '0' && c <= '9', strings.IndexByte("/._~-", c) >= 0:
			b.WriteByte(c)
		default:
			fmt.Fprintf(&b, "%%%02X", c)
		}
	}
	return b.String()
}

func osc7(dir string) string {
	return encode(dir) + "\a"
}

func TestShellIntegration(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("zsh and bash only")
	}
	for _, tc := range []struct {
		shell string
		login bool
	}{
		{"zsh", false}, {"zsh", true}, {"bash", false}, {"bash", true},
	} {
		name := tc.shell
		if tc.login {
			name += " login"
		}
		t.Run(name, func(t *testing.T) {
			program, err := exec.LookPath(tc.shell)
			if err != nil {
				t.Skipf("%s is not installed", tc.shell)
			}
			if tc.shell == "zsh" && os.Getenv("ZDOTDIR") != "" {
				t.Skip("ZDOTDIR is set in this environment")
			}

			home, err := filepath.EvalSymlinks(t.TempDir())
			if err != nil {
				t.Fatal(err)
			}
			// The user's own startup files must still run.
			for _, f := range []string{".zshrc", ".bashrc", ".bash_profile"} {
				if err := os.WriteFile(filepath.Join(home, f), []byte("echo user-rc-$((40+2))\n"), 0o644); err != nil {
					t.Fatal(err)
				}
			}
			dir := filepath.Join(home, "dir with space-\u00e9")
			if err := os.MkdirAll(filepath.Join(dir, "sub"), 0o755); err != nil {
				t.Fatal(err)
			}

			var args []string
			if tc.login {
				args = []string{"-l"}
			}
			s, out, done := run(t, context.Background(), Options{
				Program: program, Args: args, Dir: dir, Cols: 120, Rows: 30,
				Env:              append(Environment("test"), "HOME="+home, "HISTFILE="+filepath.Join(home, "history")),
				ShellIntegration: true,
			})
			if s.IntegrationScript() == "" {
				t.Fatal("no integration script for a supported shell")
			}

			out.waitFor(t, "user-rc-42")
			out.waitFor(t, osc7(dir))
			out.waitFor(t, "\x1b]133;A")
			out.waitFor(t, "\x1b]133;B\a")

			sub := filepath.Join(dir, "sub")
			if tc.shell == "zsh" {
				// The hidden key changes folder; text the user has typed stays.
				out.waitFor(t, "dirhatch=zle")
				s.Write([]byte("echo kept-$((1+1))"))
				s.Write([]byte("\x1b[5001~" + encode(sub) + "\a"))
				out.waitFor(t, osc7(sub))
				s.Write([]byte("\r"))
				out.waitFor(t, "kept-2")
				if strings.Contains(out.String(), "cd --") {
					t.Fatal("a cd command was typed")
				}
			} else {
				s.Write([]byte(" cd -- 'sub'\r"))
				out.waitFor(t, osc7(sub))
			}

			s.Write([]byte("echo zd=${ZDOTDIR-unset} hc=$HISTCONTROL\r"))
			if tc.shell == "zsh" {
				out.waitFor(t, "zd=unset")
			} else {
				out.waitFor(t, "ignorespace")
			}

			s.Write([]byte("exit\r"))
			waitExit(t, done)
		})
	}
}

func TestManualScriptLoadsHooks(t *testing.T) {
	program, err := exec.LookPath("bash")
	if err != nil || runtime.GOOS == "windows" {
		t.Skip("needs bash")
	}
	in, ok := shellIntegration(program, nil)
	if !ok {
		t.Fatal("bash should be supported")
	}
	dir, err := filepath.EvalSymlinks(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	// A shell without hooks, like the one started by sudo -s.
	s, out, done := run(t, context.Background(), Options{
		Program: program, Args: []string{"--norc", "--noprofile"}, Dir: dir, Cols: 80, Rows: 24,
	})
	s.Write([]byte(". '" + in.manualScript + "'\r"))
	out.waitFor(t, osc7(dir))
	s.Write([]byte("exit\r"))
	waitExit(t, done)
}

func TestUnsupportedShellHasNoIntegration(t *testing.T) {
	if _, ok := shellIntegration("/bin/sh", nil); ok {
		t.Fatal("sh should not be supported")
	}
}
