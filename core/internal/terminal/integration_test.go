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
				Env:              append(Environment("test", "t0ken", "tok3n"), "HOME="+home, "HISTFILE="+filepath.Join(home, "history")),
				ShellIntegration: true,
			})
			if s.IntegrationScript() == "" {
				t.Fatal("no integration script for a supported shell")
			}

			out.waitFor(t, "user-rc-42")
			out.waitFor(t, osc7(dir))
			// The marks carry the token: printed text cannot fake them.
			out.waitFor(t, "\x1b]133;A")
			out.waitFor(t, "token=tok3n\a")
			out.waitFor(t, "\x1b]133;B;token=tok3n\a")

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

// A quoted word reaches the program unchanged in each shell, also when it
// tries to end the quotes. fish also reads \' inside single quotes, so a
// word quoted only for sh could run a command there.
func TestShellQuoteInEachShell(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("POSIX shells and fish")
	}
	words := []string{"plain", "two words", "it's", `back\slash`, `x\';touch injected;#`, `\\'`, `'\''`,
		"$(touch injected)", "`touch injected`", "new\nline", "*?[a]{b,c}~#;|&<>!%", ""}
	found := 0
	for _, shell := range []string{"sh", "bash", "zsh", "dash", "ksh", "fish"} {
		program, err := exec.LookPath(shell)
		if err != nil {
			continue
		}
		found++
		if !QuotesKnown(program) {
			t.Errorf("%s: quotes not known", program)
		}
		dir := t.TempDir()
		for _, word := range words {
			cmd := exec.Command(program, "-c", "printf '%s' "+ShellQuote(word))
			cmd.Dir = dir
			// Not the user's startup files.
			cmd.Env = append(os.Environ(), "HOME="+dir, "XDG_CONFIG_HOME="+dir, "ZDOTDIR="+dir)
			out, err := cmd.Output()
			if err != nil || string(out) != word {
				t.Errorf("%s: %q came out as %q (%v)", shell, word, out, err)
			}
		}
		if _, err := os.Stat(filepath.Join(dir, "injected")); err == nil {
			t.Errorf("%s: a quoted word ran a command", shell)
		}
	}
	if found == 0 {
		t.Skip("no shell found")
	}
	for _, shell := range []string{"/usr/bin/nu", "/bin/tcsh"} {
		if QuotesKnown(shell) || RemoteCommand(shell, "/srv/x", "", "1.0", "") != "" {
			t.Errorf("%s: a command for a shell whose quotes are not known", shell)
		}
	}
}

// Without the user's own cache folder, the hooks are not put in a shared
// one, where another user could have written them first.
func TestNoHooksWithoutCacheFolder(t *testing.T) {
	t.Setenv("HOME", "")
	t.Setenv("XDG_CACHE_HOME", "")
	t.Setenv("LocalAppData", "")
	if dir, err := installScripts(); err == nil {
		t.Fatalf("hooks installed in %s", dir)
	}
}

func TestSSHIsHandedToDirHatch(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("zsh and bash only")
	}
	for _, shell := range []string{"zsh", "bash"} {
		t.Run(shell, func(t *testing.T) {
			program, err := exec.LookPath(shell)
			if err != nil {
				t.Skipf("%s is not installed", shell)
			}
			if shell == "zsh" && os.Getenv("ZDOTDIR") != "" {
				t.Skip("ZDOTDIR is set in this environment")
			}
			home, err := filepath.EvalSymlinks(t.TempDir())
			if err != nil {
				t.Fatal(err)
			}
			// A fake ssh shows which commands reach the real one.
			bin := filepath.Join(home, "bin")
			os.Mkdir(bin, 0o755)
			fake := "#!/bin/sh\necho \"real-ssh:$*\"\n"
			if err := os.WriteFile(filepath.Join(bin, "ssh"), []byte(fake), 0o755); err != nil {
				t.Fatal(err)
			}
			env := append(Environment("test", "t0ken", ""), "HOME="+home, "PATH="+bin+":"+os.Getenv("PATH"))
			s, out, done := run(t, context.Background(), Options{
				Program: program, Dir: home, Cols: 200, Rows: 30, Env: env, ShellIntegration: true,
			})
			out.waitFor(t, "\x1b]133;B\a")

			s.Write([]byte("ssh -p 2222 -l bob example.org\r"))
			out.waitFor(t, "\x1b]6973;ssh;t0ken;bob%40example.org%3A2222\a")
			out.waitFor(t, "DirHatch: opening bob@example.org:2222")
			s.Write([]byte("ssh ssh://amy@h2:2200/\r"))
			out.waitFor(t, "\x1b]6973;ssh;t0ken;amy%40h2%3A2200\a")
			// Everything else runs the real ssh.
			s.Write([]byte("ssh -L 1:a:2 tunnel.example\r"))
			out.waitFor(t, "real-ssh:-L 1:a:2 tunnel.example")
			s.Write([]byte("ssh h3 uptime\r"))
			out.waitFor(t, "real-ssh:h3 uptime")
			s.Write([]byte("command ssh h4\r"))
			out.waitFor(t, "real-ssh:h4")
			s.Write([]byte("ssh h5 </dev/null\r"))
			out.waitFor(t, "real-ssh:h5")
			// Not in a shell DirHatch did not start for its local terminal.
			s.Write([]byte("DIRHATCH_SSH= " + program + " -i\r"))
			s.Write([]byte(". " + filepath.Join(filepath.Dir(s.IntegrationScript()), "dirhatch."+shell) + "; ssh h6\r"))
			out.waitFor(t, "real-ssh:h6")
			s.Write([]byte("exit\r"))
			s.Write([]byte("exit\r"))
			waitExit(t, done)
		})
	}
}

// In a locale without UTF-8, some versions of bash (3.2 on macOS) take bytes
// above 127 for Alt+key, and a pound sign (Alt+# in its second byte) would submit
// the line.
func TestBashKeepsNonASCIIText(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("zsh and bash only")
	}
	programs := []string{"/bin/bash"}
	if program, err := exec.LookPath("bash"); err == nil && program != programs[0] {
		programs = append(programs, program)
	}
	for _, program := range programs {
		t.Run(program, func(t *testing.T) {
			if _, err := os.Stat(program); err != nil {
				t.Skip("not installed")
			}
			home, err := filepath.EvalSymlinks(t.TempDir())
			if err != nil {
				t.Fatal(err)
			}
			env := append(Environment("test", "t0ken", ""), "HOME="+home, "LC_ALL=C")
			s, out, done := run(t, context.Background(), Options{
				Program: program, Dir: home, Cols: 200, Rows: 30, Env: env, ShellIntegration: true,
			})
			out.waitFor(t, "\x1b]133;B\a")
			s.Write([]byte("cd 'x\u00a3touch injected;#'\r"))
			s.Write([]byte("echo do''ne\r"))
			out.waitFor(t, "done")
			if _, err := os.Stat(filepath.Join(home, "injected")); err == nil {
				t.Fatal("a quoted name ran a command")
			}
			s.Write([]byte("exit\r"))
			waitExit(t, done)
		})
	}
}
