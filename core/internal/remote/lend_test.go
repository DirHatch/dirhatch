// SPDX-License-Identifier: MPL-2.0

//go:build !windows

package remote

import (
	"bufio"
	"context"
	"fmt"
	"io"
	"io/fs"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"runtime"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"testing"
	"time"

	"github.com/pkg/sftp"

	"github.com/DirHatch/dirhatch/core/internal/terminal"
	"github.com/DirHatch/dirhatch/core/internal/testsshd"
)

func TestMain(m *testing.M) {
	// The lend tests start this binary as the root shell's SFTP server.
	if os.Getenv("DIRHATCH_TEST_SFTP_SERVER") == "1" {
		server, err := sftp.NewServer(struct {
			io.Reader
			io.WriteCloser
		}{os.Stdin, os.Stdout})
		if err == nil {
			server.Serve()
		}
		os.Exit(0)
	}
	os.Exit(m.Run())
}

// lendServer is the server part of lend.sh.
const lendServer = `exec <"$1/in" >"$1/out" 2>/dev/null
rm -rf "$1"
IFS= read -r t || exit 1
[ "$t" = "$DIRHATCH_TOKEN" ] || exit 1
unset DIRHATCH_TOKEN
shift
exec "$@"`

const testToken = "0123456789abcdef0123456789abcdef"

// startLendServer makes the pipes like lend.sh (but owned by the test user)
// and starts the server on them.
func startLendServer(t *testing.T, token string) (string, *exec.Cmd) {
	t.Helper()
	dir, err := os.MkdirTemp("/tmp", "dirhatch-lend.")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { os.RemoveAll(dir) })
	for _, name := range []string{"in", "out"} {
		if err := syscall.Mkfifo(filepath.Join(dir, name), 0o600); err != nil {
			t.Fatal(err)
		}
	}
	cmd := exec.Command("sh", "-c", lendServer, "dirhatch-lend", dir, os.Args[0])
	cmd.Env = append(os.Environ(), "DIRHATCH_TOKEN="+token, "DIRHATCH_TEST_SFTP_SERVER=1")
	if err := cmd.Start(); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() {
		cmd.Process.Kill()
		cmd.Wait()
	})
	return dir, cmd
}

func waitLost(t *testing.T, c *Connection) {
	t.Helper()
	select {
	case <-c.lost:
	case <-time.After(5 * time.Second):
		t.Fatal("the lend did not end")
	}
}

func TestLocalLendServesSFTP(t *testing.T) {
	data := t.TempDir()
	os.WriteFile(filepath.Join(data, "a.txt"), []byte("hi"), 0o644)
	dir, server := startLendServer(t, testToken)

	lend, err := openLocalLend(context.Background(), Lend{Dir: dir, Token: testToken})
	if err != nil {
		t.Fatal(err)
	}
	defer lend.Close()
	if !lend.IsLend() || lend.Target.User != "root" {
		t.Fatalf("lend %+v", lend.Target)
	}
	entries, err := lend.FS().ReadDir(data)
	if err != nil || len(entries) != 1 || entries[0].Name() != "a.txt" {
		t.Fatalf("ReadDir: %v %v", entries, err)
	}
	if _, err := os.Stat(dir); !os.IsNotExist(err) {
		t.Fatalf("the server did not remove the pipes' folder: %v", err)
	}

	// When the root shell exits, the supervisor stops the server.
	server.Process.Kill()
	waitLost(t, lend)
	if _, err := lend.FS().ReadDir(data); err == nil {
		t.Fatal("ReadDir works after the lend ended")
	}
}

func TestLocalLendWrongToken(t *testing.T) {
	dir, _ := startLendServer(t, testToken)
	_, err := openLocalLend(context.Background(), Lend{Dir: dir, Token: "ffffffffffffffffffffffffffffffff"})
	if code := errorCode(err); code != CodeLendFailed {
		t.Fatalf("got %v (%s), want %s", err, code, CodeLendFailed)
	}
}

func TestLocalLendWithoutServerTimesOut(t *testing.T) {
	dir, err := os.MkdirTemp("/tmp", "dirhatch-lend.")
	if err != nil {
		t.Fatal(err)
	}
	defer os.RemoveAll(dir)
	for _, name := range []string{"in", "out"} {
		syscall.Mkfifo(filepath.Join(dir, name), 0o600)
	}
	ctx, cancel := context.WithTimeout(context.Background(), 300*time.Millisecond)
	defer cancel()
	if _, err := openLocalLend(ctx, Lend{Dir: dir, Token: testToken}); errorCode(err) != CodeLendFailed {
		t.Fatalf("got %v, want %s", err, CodeLendFailed)
	}
}

func TestRemoteLendServesSFTP(t *testing.T) {
	data := t.TempDir()
	os.WriteFile(filepath.Join(data, "b.txt"), []byte("hi"), 0o644)
	server := startServer(t, testsshd.Options{Password: "pw", Root: data})
	e := newEnv(t, map[string]*testsshd.Server{"test": server}, "")
	p := &scripted{answers: map[PromptKind][]string{PromptHostKey: {"yes"}, PromptPassword: {"pw"}}}
	c, err := connect(t, e, "test", p)
	if err != nil {
		t.Fatal(err)
	}

	dir, lendServerCmd := startLendServer(t, testToken)
	lend, err := c.openLend(context.Background(), Lend{Dir: dir, Token: testToken})
	if err != nil {
		t.Fatal(err)
	}
	if got := lend.Target.Label(); got != "root@test:"+strconv.Itoa(server.Port()) {
		t.Fatalf("label %q", got)
	}
	entries, err := lend.FS().ReadDir(data)
	if err != nil || len(entries) != 1 || entries[0].Name() != "b.txt" {
		t.Fatalf("ReadDir: %v %v", entries, err)
	}
	if _, err := lend.OpenTerminal(context.Background(), TerminalOptions{}); err == nil {
		t.Fatal("a lend opened a terminal")
	}

	// Closing the lend stops the server (its input ends).
	lend.Close()
	done := make(chan error, 1)
	go func() { done <- lendServerCmd.Wait() }()
	select {
	case <-done:
	case <-time.After(5 * time.Second):
		t.Fatal("the server did not stop")
	}
}

func TestRemoteLendEndsWithConnection(t *testing.T) {
	server := startServer(t, testsshd.Options{Password: "pw", Root: t.TempDir()})
	e := newEnv(t, map[string]*testsshd.Server{"test": server}, "")
	p := &scripted{answers: map[PromptKind][]string{PromptHostKey: {"yes"}, PromptPassword: {"pw"}}}
	c, err := connect(t, e, "test", p)
	if err != nil {
		t.Fatal(err)
	}
	dir, _ := startLendServer(t, testToken)
	lend, err := c.openLend(context.Background(), Lend{Dir: dir, Token: testToken})
	if err != nil {
		t.Fatal(err)
	}
	c.Close()
	waitLost(t, lend)
}

type fakeInfo struct {
	mode fs.FileMode
	uid  uint32
}

func (f fakeInfo) Name() string       { return "x" }
func (f fakeInfo) Size() int64        { return 0 }
func (f fakeInfo) Mode() fs.FileMode  { return f.mode }
func (f fakeInfo) ModTime() time.Time { return time.Time{} }
func (f fakeInfo) IsDir() bool        { return f.mode.IsDir() }
func (f fakeInfo) Sys() any           { return f.uid }

func TestCheckLend(t *testing.T) {
	const dir = "/tmp/dirhatch-lend.abc123"
	good := map[string]fakeInfo{
		dir:          {fs.ModeDir | 0o711, 0},
		dir + "/in":  {fs.ModeNamedPipe | 0o600, 501},
		dir + "/out": {fs.ModeNamedPipe | 0o600, 501},
	}
	uid := func(info fs.FileInfo) (uint32, bool) { return info.Sys().(uint32), true }
	check := func(l Lend, files map[string]fakeInfo) error {
		return checkLend(l, func(p string) (fs.FileInfo, error) {
			if info, ok := files[p]; ok {
				return info, nil
			}
			return nil, fs.ErrNotExist
		}, uid)
	}
	with := func(p string, info fakeInfo) map[string]fakeInfo {
		files := map[string]fakeInfo{}
		for k, v := range good {
			files[k] = v
		}
		files[p] = info
		return files
	}
	lend := Lend{Dir: dir, Token: testToken, BaseUID: 501}
	if err := check(lend, good); err != nil {
		t.Fatalf("good lend refused: %v", err)
	}
	for name, tc := range map[string]struct {
		lend  Lend
		files map[string]fakeInfo
	}{
		"folder not root's":    {lend, with(dir, fakeInfo{fs.ModeDir | 0o711, 501})},
		"folder writable":      {lend, with(dir, fakeInfo{fs.ModeDir | 0o777, 0})},
		"folder is a link":     {lend, with(dir, fakeInfo{fs.ModeSymlink | 0o777, 0})},
		"sticky folder":        {lend, with(dir, fakeInfo{fs.ModeDir | fs.ModeSticky | 0o711, 0})},
		"pipe of another user": {lend, with(dir+"/in", fakeInfo{fs.ModeNamedPipe | 0o600, 502})},
		"pipe for everyone":    {lend, with(dir+"/out", fakeInfo{fs.ModeNamedPipe | 0o666, 501})},
		"file, not a pipe":     {lend, with(dir+"/out", fakeInfo{0o600, 501})},
		"other folder":         {Lend{Dir: "/home/x/dirhatch-lend.abc", Token: testToken, BaseUID: 501}, good},
		"bad token":            {Lend{Dir: dir, Token: "x';rm", BaseUID: 501}, good},
		"another base user":    {Lend{Dir: dir, Token: testToken, BaseUID: 502}, good},
	} {
		if err := check(tc.lend, tc.files); errorCode(err) != CodeLendRefused {
			t.Errorf("%s: got %v, want %s", name, err, CodeLendRefused)
		}
	}
}

func TestPrivateGroup(t *testing.T) {
	const passwd = "root:x:0:0:root:/root:/bin/bash\n# comment\n\n" +
		"tester:x:1000:1000:Tester:/home/tester:/bin/bash\n" +
		"other:x:1001:1001::/home/other:/bin/sh\n" +
		"team:x:1002:100::/home/team:/bin/sh\n"
	const group = "root:x:0:\nusers:x:100:tester,other\ntester:x:1000:\nother:x:1001:\n"
	if gid, ok := privateGroup(passwd, group, 1000); !ok || gid != 1000 {
		t.Fatalf("private group: %d, %v", gid, ok)
	}
	if gid, ok := privateGroup(passwd, "tester:x:1000:tester\n", 1000); !ok || gid != 1000 {
		t.Fatalf("group that lists only the user: %d, %v", gid, ok)
	}
	for name, tc := range map[string]struct {
		passwd, group string
		uid           uint32
	}{
		"user not in passwd":       {passwd, group, 1005},
		"primary group is shared":  {passwd, group, 1002},
		"primary group is root":    {passwd, group, 0},
		"group lists another user": {passwd, "tester:x:1000:other\n", 1000},
		"group has another name":   {passwd, "staff:x:1000:\n", 1000},
		"group not in group":       {passwd, "root:x:0:\n", 1000},
		"group twice":              {passwd, group + "tester2:x:1000:\n", 1000},
		"another user with gid":    {passwd + "guest:x:1003:1000::/:/bin/sh\n", group, 1000},
		"uid twice":                {passwd + "alias:x:1000:1000::/:/bin/sh\n", group, 1000},
		"NIS entries":              {passwd, group + "+::::\n", 1000},
		"broken line":              {passwd + "broken\n", group, 1000},
	} {
		if gid, ok := privateGroup(tc.passwd, tc.group, tc.uid); ok {
			t.Errorf("%s: got private group %d", name, gid)
		}
	}
}

// TestRootLend runs lend.sh as root, where sudo works without a password
// (CI): the whole way from the root shell's hooks to a root panel. To run it
// by hand, start lend.sh with sudo yourself and pass what it printed:
// DIRHATCH_TEST_ROOT_LEND="<dir> <token> <shell pid>".
func TestRootLend(t *testing.T) {
	if os.Getuid() == 0 {
		t.Skip("must run as a normal user")
	}
	var dir, token string
	var exitShell func()
	if given := os.Getenv("DIRHATCH_TEST_ROOT_LEND"); given != "" {
		var pid string
		if n, _ := fmt.Sscan(given, &dir, &token, &pid); n != 3 {
			t.Fatalf("DIRHATCH_TEST_ROOT_LEND=%q", given)
		}
		shellPid, _ := strconv.Atoi(pid)
		exitShell = func() { syscall.Kill(shellPid, syscall.SIGKILL) }
	} else {
		dir, token, exitShell = startRootLend(t)
	}

	lend, err := OpenLocalLend(context.Background(), Lend{Dir: dir, Token: token, BaseUID: uint32(os.Getuid())})
	if err != nil {
		t.Fatal(err)
	}
	defer lend.Close()
	rootHome := "/root"
	if runtime.GOOS == "darwin" {
		rootHome = "/var/root"
	}
	if _, err := lend.FS().ReadDir(rootHome); err != nil {
		t.Fatalf("root's home through the lend: %v", err)
	}

	// The supervisor stops the server when the root shell exits.
	exitShell()
	select {
	case <-lend.lost:
	case <-time.After(5 * time.Second):
		t.Fatal("the lend did not end with the root shell")
	}
}

// startRootLend runs lend.sh with sudo -n for a stand-in root shell, and
// returns how to make that shell exit.
func startRootLend(t *testing.T) (dir, token string, exitShell func()) {
	t.Helper()
	if exec.Command("sudo", "-n", "true").Run() != nil {
		t.Skip("needs sudo without a password")
	}
	files, _, err := terminal.IntegrationFiles()
	if err != nil {
		t.Fatal(err)
	}
	script := filepath.Join(t.TempDir(), "lend.sh")
	if err := os.WriteFile(script, files["lend.sh"], 0o644); err != nil {
		t.Fatal(err)
	}
	shell := exec.Command("sleep", "60")
	if err := shell.Start(); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { shell.Process.Kill() })

	cmd := exec.Command("sudo", "-n", "sh", script, strconv.Itoa(shell.Process.Pid), strconv.Itoa(os.Getuid()), "")
	stdout, _ := cmd.StdoutPipe()
	if err := cmd.Start(); err != nil {
		t.Fatal(err)
	}
	out, _ := bufio.NewReader(stdout).ReadString('\a')
	cmd.Wait()
	if m := regexp.MustCompile(`6973;lend-failed;(.*)\a`).FindStringSubmatch(out); m != nil {
		t.Skipf("no root panel here: %s", m[1])
	}
	m := regexp.MustCompile(`\x1b\]6973;lend;([^;]+);([0-9a-f]+)\a`).FindStringSubmatch(out)
	if m == nil {
		t.Fatalf("no lend in %q", out)
	}
	// Reaped at once, like sudo reaps a root shell: a zombie still counts
	// as running for kill -0.
	return m[1], m[2], func() {
		shell.Process.Kill()
		shell.Wait()
	}
}

// TestRootLendFromTerminal types `sudo -s` into a shell with the DirHatch
// hooks, where sudo works without a password (CI), and opens the lend that
// the root shell offers: the same way as the app.
func TestRootLendFromTerminal(t *testing.T) {
	if os.Getuid() == 0 {
		t.Skip("must run as a normal user")
	}
	if exec.Command("sudo", "-n", "true").Run() != nil {
		t.Skip("needs sudo without a password")
	}
	bash, err := exec.LookPath("bash")
	if err != nil {
		t.Skip("needs bash")
	}
	home := t.TempDir()
	// Like a user's own function that always runs `command sudo`.
	os.WriteFile(filepath.Join(home, ".bashrc"), []byte(`sudo() { command sudo "$@"; }`+"\n"), 0o644)
	shell, err := terminal.Start(terminal.Options{
		Program: bash, Dir: home, Cols: 200, Rows: 40, ShellIntegration: true,
		Env: append(terminal.Environment("test", "t0ken", ""), "HOME="+home, "SHELL="+bash),
	})
	if err != nil {
		t.Fatal(err)
	}
	var mu sync.Mutex
	var out strings.Builder
	done := make(chan int, 1)
	go func() {
		done <- shell.Run(context.Background(), func(b []byte) {
			mu.Lock()
			out.Write(b)
			mu.Unlock()
		})
	}()
	defer func() {
		shell.Write([]byte("exit\rexit\r"))
		select {
		case <-done:
		case <-time.After(10 * time.Second):
		}
	}()
	waitOut := func(re *regexp.Regexp) []string {
		t.Helper()
		deadline := time.Now().Add(20 * time.Second)
		for {
			mu.Lock()
			text := out.String()
			mu.Unlock()
			if m := re.FindStringSubmatch(text); m != nil {
				return m
			}
			if time.Now().After(deadline) {
				t.Fatalf("no %v in %q", re, text)
			}
			time.Sleep(20 * time.Millisecond)
		}
	}

	waitOut(regexp.MustCompile("\x1b\\]133;B\a"))
	shell.Write([]byte("sudo -s\r"))
	m := waitOut(regexp.MustCompile("\x1b\\]6973;lend(-failed;[^\a]*|;([^;\a]+);([0-9a-f]+))\a"))
	if m[2] == "" {
		t.Skipf("no root panel here: %s", m[1])
	}
	lend, err := OpenLocalLend(context.Background(), Lend{Dir: m[2], Token: m[3], BaseUID: uint32(os.Getuid())})
	if err != nil {
		t.Fatal(err)
	}
	defer lend.Close()
	rootHome := "/root"
	if runtime.GOOS == "darwin" {
		rootHome = "/var/root"
	}
	if _, err := lend.FS().ReadDir(rootHome); err != nil {
		t.Fatalf("root's home through the lend: %v", err)
	}

	// exit in the root shell ends the lend.
	shell.Write([]byte("exit\r"))
	select {
	case <-lend.lost:
	case <-time.After(5 * time.Second):
		t.Fatal("the lend did not end with the root shell")
	}
}
