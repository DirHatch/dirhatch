// SPDX-License-Identifier: MPL-2.0

package terminal

import (
	"context"
	"io/fs"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"runtime"
	"strings"
	"testing"
	"time"
)

// fakeSudo runs the command like sudo -s and sudo -i do, without changing
// the user: sudo escapes every character except letters, digits, _, -, and
// $, and runs the result with "$SHELL -c" (-s) or the target's login shell
// (-i). Like sudo's env_reset, it does not pass DIRHATCH_TOKEN on.
const fakeSudo = `#!/bin/sh
unset DIRHATCH_TOKEN
mode=
while [ $# -gt 0 ]; do
  case $1 in
    --) shift; break ;;
    -*)
      case $1 in -*i*) mode=i ;; -*s*) mode=s ;; esac
      case $1 in -*[ug]) shift ;; esac
      ;;
    *) break ;;
  esac
  shift
done
echo "fake-sudo:$mode:$#"
cmd=
for a do
  cmd="$cmd $(printf '%s' "$a" | sed 's/[^A-Za-z0-9_$-]/\\&/g')"
done
case $mode in
  s) exec "$SHELL" -c "$cmd" ;;
  i) cd "$HOME" && SHELL=$TARGET_SHELL exec "$TARGET_SHELL" -l -c "$cmd" ;;
esac
exec "$@"
`

// fakeSu understands the util-linux, BusyBox, and BSD forms that switch.sh
// uses and runs the command with the target's shell, like su does.
const fakeSu = `#!/bin/sh
if [ "$1" = --help ]; then echo " --session-command"; exit 0; fi
cmd= login=
while [ $# -gt 0 ]; do
  case $1 in
    --session-command | -c) cmd=$2; shift ;;
    - | -l) login=-l ;;
  esac
  shift
done
echo "fake-su"
[ -z "$login" ] || cd "$HOME"
SHELL=$TARGET_SHELL exec "$TARGET_SHELL" $login -c "$cmd"
`

var userReport = regexp.MustCompile("\x1b\\]6973;user;([0-9]+);([^;\a]*);([0-9]+)\a")

// pids returns the shell pids reported so far, in order.
func pids(o *output) []string {
	var list []string
	for _, m := range userReport.FindAllStringSubmatch(o.String(), -1) {
		list = append(list, m[3])
	}
	return list
}

// nextMark waits for the first prompt end mark (OSC 133 B) after offset in
// o, and returns it.
func nextMark(t *testing.T, o *output, offset int) string {
	t.Helper()
	deadline := time.Now().Add(10 * time.Second)
	for {
		rest := o.String()[offset:]
		if i := strings.Index(rest, "\x1b]133;B"); i >= 0 {
			if j := strings.IndexByte(rest[i:], '\a'); j >= 0 {
				return rest[i : i+j+1]
			}
		}
		if time.Now().After(deadline) {
			t.Fatalf("no prompt mark in %q", rest)
		}
		time.Sleep(10 * time.Millisecond)
	}
}

func waitForPid(t *testing.T, o *output, accept func(string) bool) string {
	t.Helper()
	deadline := time.Now().Add(10 * time.Second)
	for {
		if list := pids(o); len(list) > 0 && accept(list[len(list)-1]) {
			return list[len(list)-1]
		}
		if time.Now().After(deadline) {
			t.Fatalf("no matching user report in %q", o.String())
		}
		time.Sleep(10 * time.Millisecond)
	}
}

func TestSwitchUserKeepsHooks(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("zsh and bash only")
	}
	// The user's own sudo function, like `sudo -s` -> `command sudo -H -s`.
	const ownSudo = "sudo() { if [ \"$1\" = -s ]; then command sudo -H -s; else command sudo \"$@\"; fi; }\n"
	cases := []struct {
		name, outer, inner, command string
		login                       bool
		rc                          string
		// The new shell gets the terminal's token: as root, from a file.
		token bool
	}{
		{"sudo -s zsh", "zsh", "zsh", "sudo -s", false, "", true},
		{"sudo -s bash", "bash", "bash", "sudo -s", false, "", true},
		{"sudo -i bash from zsh", "zsh", "bash", "sudo -i", true, "", true},
		{"sudo -i zsh from bash", "bash", "zsh", "sudo -iu root", true, "", true},
		{"su - bash", "bash", "bash", "su -", true, "", true},
		{"sudo su zsh", "zsh", "zsh", "sudo su", false, "", true},
		{"own sudo function zsh", "zsh", "zsh", "sudo -s", false, ownSudo, true},
		{"own sudo function bash", "bash", "bash", "sudo -s", false, ownSudo, true},
		// Not root: the whole boot script goes in the command line, and the
		// other user could not read a file with the token.
		{"sudo -u another user", "bash", "zsh", "sudo -u nobody -s", false, "", false},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			outer, err := exec.LookPath(tc.outer)
			if err != nil {
				t.Skipf("%s is not installed", tc.outer)
			}
			inner, err := exec.LookPath(tc.inner)
			if err != nil {
				t.Skipf("%s is not installed", tc.inner)
			}
			if os.Getenv("ZDOTDIR") != "" {
				t.Skip("ZDOTDIR is set in this environment")
			}
			home, err := filepath.EvalSymlinks(t.TempDir())
			if err != nil {
				t.Fatal(err)
			}
			tmp := filepath.Join(home, "tmp")
			bin := filepath.Join(home, "bin")
			for _, d := range []string{tmp, bin, filepath.Join(home, "sub")} {
				if err := os.Mkdir(d, 0o755); err != nil {
					t.Fatal(err)
				}
			}
			files := map[string]string{
				"bin/sudo": fakeSudo, "bin/su": fakeSu,
				// Profiles count how often they run: once per login.
				".bash_profile": "echo profile-run\n", ".zprofile": "echo profile-run\n",
				".bashrc": "echo rc-run\n" + tc.rc, ".zshrc": "echo rc-run\n" + tc.rc,
			}
			for name, text := range files {
				if err := os.WriteFile(filepath.Join(home, name), []byte(text), 0o755); err != nil {
					t.Fatal(err)
				}
			}

			env := append(Environment("test", "t0ken", "tok3n"), "HOME="+home, "TMPDIR="+tmp, "SHELL="+inner,
				"TARGET_SHELL="+inner, "PATH="+bin+":"+os.Getenv("PATH"),
				"HISTFILE="+filepath.Join(home, "history"))
			s, out, done := run(t, context.Background(), Options{
				Program: outer, Dir: home, Cols: 200, Rows: 30, Env: env, ShellIntegration: true,
			})
			out.waitFor(t, "\x1b]133;B;token=tok3n\a")
			base := waitForPid(t, out, func(string) bool { return true })

			// Other sudo commands run the real program.
			s.Write([]byte("sudo echo pass-$((1+1))\r"))
			out.waitFor(t, "pass-2")

			before := strings.Count(out.String(), "profile-run")
			s.Write([]byte(tc.command + "\r"))
			out.waitFor(t, "fake-s")
			waitForPid(t, out, func(p string) bool { return p != base })
			if got := strings.Count(out.String(), "profile-run") - before; tc.login && got != 1 {
				t.Fatalf("profile ran %d times after %s, want once: %q", got, tc.command, out.String())
			}

			// Panel sync works in the new shell.
			s.Write([]byte(" cd -- sub\r"))
			out.waitFor(t, osc7(filepath.Join(home, "sub")))
			s.Write([]byte("echo in-$((20+3))-${__dirhatch_switched:+switched}\r"))
			out.waitFor(t, "in-23-switched")
			// The new shell has its own bin/, not the first shell's.
			baseBin := filepath.Join(filepath.Dir(s.IntegrationScript()), "bin")
			s.Write([]byte("case :$PATH: in *:" + baseBin + ":*) echo base-bin-$((1+1));; *) echo own-bin-$((2+2));; esac\r"))
			out.waitFor(t, "own-bin-4")
			want := "\x1b]133;B\a"
			if tc.token {
				want = "\x1b]133;B;token=tok3n\a"
			}
			if got := nextMark(t, out, strings.LastIndex(out.String(), "own-bin-4")); got != want {
				t.Fatalf("prompt mark %q, want %q", got, want)
			}
			if left, _ := filepath.Glob(filepath.Join(filepath.Dir(s.IntegrationScript()), ".token-*")); len(left) != 0 {
				t.Fatalf("token file left: %v", left)
			}

			s.Write([]byte("exit\r"))
			waitForPid(t, out, func(p string) bool { return p == base })
			if entries, _ := os.ReadDir(tmp); len(entries) != 0 {
				t.Fatalf("private folder left in %s: %v", tmp, entries)
			}

			s.Write([]byte("exit\r"))
			waitExit(t, done)
		})
	}
}

func TestSwitchPassesOtherCommandsThrough(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("POSIX shell only")
	}
	dir := scriptsDir(t)
	for _, args := range [][]string{
		{"sudo", "ls"}, {"sudo", "-s", "ls"}, {"sudo", "-l"}, {"sudo", "--login"},
		{"sudo", "-s", "-i"}, {"sudo", "-x"}, {"sudo"}, {"su", "-c", "id"},
		{"su", "root", "extra"}, {"su", "-m"}, {"sudo", "-s", "su"},
	} {
		cmd := exec.Command("sh", append([]string{filepath.Join(dir, "switch.sh"), dir, "501", ""}, args...)...)
		got, err := cmd.Output()
		if err != nil || len(got) != 0 {
			t.Errorf("%v: got %q, %v; want no output", args, got, err)
		}
	}
}

// TestSwitchCommandIsSafeForSudo checks that the command after `sudo -s --`
// survives sudo's escaping: no $ (sudo does not escape it) and one line.
func TestSwitchCommandIsSafeForSudo(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("POSIX shell only")
	}
	dir := scriptsDir(t)
	out, err := exec.Command("sh", filepath.Join(dir, "switch.sh"), dir, "501", "/opt/core", "sudo", "-s").Output()
	if err != nil {
		t.Fatal(err)
	}
	line := strings.TrimSuffix(string(out), "\n")
	code := line[strings.Index(line, "/bin/sh -c '")+len("/bin/sh -c '"):]
	if strings.ContainsAny(code, "$\n") {
		t.Fatalf("command has $ or a newline: %q", code)
	}
}

func TestHookFilesAreASCII(t *testing.T) {
	files, _, err := IntegrationFiles()
	if err != nil {
		t.Fatal(err)
	}
	for name, data := range files {
		for i, c := range data {
			if c >= 0x80 || (c < 0x20 && c != '\n' && c != '\t') {
				t.Errorf("%s: byte %#x at %d; the boot script must stay ASCII", name, c, i)
				break
			}
		}
		if len(data) > 0 && data[len(data)-1] != '\n' {
			t.Errorf("%s does not end with a newline", name)
		}
	}
	// switch.sh copies every hook file into the boot script.
	list, err := fs.ReadFile(scripts, "shellintegration/switch.sh")
	if err != nil {
		t.Fatal(err)
	}
	for name := range files {
		if !strings.Contains(string(list), name+" ") && !strings.Contains(string(list), name+"'") &&
			!strings.Contains(string(list), name+"\n") {
			t.Errorf("switch.sh does not copy %s", name)
		}
	}
}

func scriptsDir(t *testing.T) string {
	t.Helper()
	dir, err := installScripts()
	if err != nil {
		t.Fatal(err)
	}
	return dir
}

// copyScripts writes the hook files to a new folder, like installScripts.
func copyScripts(t *testing.T) string {
	t.Helper()
	files, _, err := IntegrationFiles()
	if err != nil {
		t.Fatal(err)
	}
	dir := t.TempDir()
	for name, data := range files {
		target := filepath.Join(dir, filepath.FromSlash(name))
		os.MkdirAll(filepath.Dir(target), 0o755)
		if err := os.WriteFile(target, data, ScriptMode(name)); err != nil {
			t.Fatal(err)
		}
	}
	return dir
}

// fakeShell is a $SHELL that only says it started.
func fakeShell(t *testing.T) string {
	t.Helper()
	p := filepath.Join(t.TempDir(), "fakeshell")
	if err := os.WriteFile(p, []byte("#!/bin/sh\necho plain-shell-started\n"), 0o755); err != nil {
		t.Fatal(err)
	}
	return p
}

// switchLine returns what switch.sh prints for args, with shell as $SHELL.
func switchLine(t *testing.T, dir, shell string, args ...string) string {
	t.Helper()
	cmd := exec.Command("sh", append([]string{filepath.Join(dir, "switch.sh"), dir, "501", ""}, args...)...)
	cmd.Env = append(os.Environ(), "SHELL="+shell)
	line, err := cmd.Output()
	if err != nil || len(line) == 0 {
		t.Fatalf("switch.sh %v: %q %v", args, line, err)
	}
	return string(line)
}

// runSudoLine runs a `sudo ... -- COMMAND` line from switch.sh without sudo.
func runSudoLine(t *testing.T, line string) string {
	t.Helper()
	run := exec.Command("sh", "-c", `sudo() { while [ "$1" != -- ]; do shift; done; shift; "$@"; }; eval "$1"`,
		"sh", line)
	run.Env = append(os.Environ(), "TMPDIR="+t.TempDir())
	out, _ := run.CombinedOutput()
	return string(out)
}

func TestSwitchShortCommandChecksTheBundle(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("POSIX shell only")
	}
	dir := copyScripts(t)
	shell := fakeShell(t)
	line := switchLine(t, dir, shell, "sudo", "-s")
	// sudo keeps its command line while the root shell runs: keep it short.
	if len(line) > 2000 || strings.Contains(line, "__dh_put") {
		t.Fatalf("command line of %d bytes: %.200q", len(line), line)
	}

	// Changed after switch.sh read it: the shell starts without the hooks,
	// and the changed text does not run.
	bundle := filepath.Join(dir, "bundle.sh")
	data, err := os.ReadFile(bundle)
	if err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(bundle, append([]byte("echo changed-text-ran\n"), data...), 0o644); err != nil {
		t.Fatal(err)
	}
	out := runSudoLine(t, line)
	if strings.Contains(out, "changed-text-ran") || !strings.Contains(out, "plain-shell-started") ||
		!strings.Contains(out, "no panel sync") {
		t.Fatalf("output %q", out)
	}
}
