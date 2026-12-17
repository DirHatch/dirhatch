// SPDX-License-Identifier: MPL-2.0

package terminal

import (
	"bytes"
	"context"
	"path/filepath"
	"runtime"
	"strings"
	"sync"
	"testing"
	"time"
)

type output struct {
	mu  sync.Mutex
	buf bytes.Buffer
}

func (o *output) add(b []byte) {
	o.mu.Lock()
	defer o.mu.Unlock()
	o.buf.Write(b)
}

func (o *output) String() string {
	o.mu.Lock()
	defer o.mu.Unlock()
	return o.buf.String()
}

func (o *output) waitFor(t *testing.T, text string) {
	t.Helper()
	deadline := time.Now().Add(10 * time.Second)
	for !strings.Contains(o.String(), text) {
		if time.Now().After(deadline) {
			t.Fatalf("output %q does not contain %q", o.String(), text)
		}
		time.Sleep(10 * time.Millisecond)
	}
}

// run starts a script and returns its output collector and a channel with
// the exit code.
func run(t *testing.T, ctx context.Context, opts Options) (*Session, *output, <-chan int) {
	t.Helper()
	s, err := Start(opts)
	if err != nil {
		t.Fatal(err)
	}
	out := &output{}
	done := make(chan int, 1)
	go func() { done <- s.Run(ctx, out.add) }()
	return s, out, done
}

func waitExit(t *testing.T, done <-chan int) int {
	t.Helper()
	select {
	case code := <-done:
		return code
	case <-time.After(10 * time.Second):
		t.Fatal("shell did not exit")
		return 0
	}
}

func shell(script string) Options {
	if runtime.GOOS == "windows" {
		return Options{Program: "cmd.exe", Args: []string{"/c", script}, Cols: 80, Rows: 24}
	}
	return Options{Program: "/bin/sh", Args: []string{"-c", script}, Cols: 80, Rows: 24}
}

func TestOutputAndExitCode(t *testing.T) {
	script := "echo hello; exit 3"
	if runtime.GOOS == "windows" {
		script = "echo hello & exit 3"
	}
	_, out, done := run(t, context.Background(), shell(script))
	if code := waitExit(t, done); code != 3 {
		t.Fatalf("exit code %d, want 3", code)
	}
	if !strings.Contains(out.String(), "hello") {
		t.Fatalf("output %q does not contain hello", out.String())
	}
}

func TestCancelKillsShell(t *testing.T) {
	script := "sleep 30"
	if runtime.GOOS == "windows" {
		script = "ping -n 30 127.0.0.1 >NUL"
	}
	ctx, cancel := context.WithCancel(context.Background())
	_, _, done := run(t, ctx, shell(script))
	time.Sleep(200 * time.Millisecond)
	start := time.Now()
	cancel()
	if code := waitExit(t, done); code != -1 {
		t.Fatalf("exit code %d, want -1", code)
	}
	if took := time.Since(start); took > 5*time.Second {
		t.Fatalf("closing took %v", took)
	}
}

func TestInputIsWrittenInOrder(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("uses a POSIX shell")
	}
	s, out, done := run(t, context.Background(), shell(`read line; echo "got:$line"`))
	for _, part := range []string{"a", "b", "c", "d", "e", "\n"} {
		s.Write([]byte(part))
	}
	out.waitFor(t, "got:abcde")
	waitExit(t, done)
}

func TestSizeAndResize(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("uses stty")
	}
	opts := shell("stty size; read x; stty size")
	opts.Cols, opts.Rows = 100, 30
	s, out, done := run(t, context.Background(), opts)
	out.waitFor(t, "30 100")
	if err := s.Resize(120, 40); err != nil {
		t.Fatal(err)
	}
	s.Write([]byte("\n"))
	out.waitFor(t, "40 120")
	waitExit(t, done)
}

func TestCtrlSDoesNotStopOutput(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("ConPTY has no flow control")
	}
	s, out, done := run(t, context.Background(), shell(`read x; echo "after-$x"`))
	// With XON/XOFF flow control, Ctrl+S would stop all output here.
	s.Write([]byte("\x13ok\n"))
	out.waitFor(t, "after-\x13ok")
	waitExit(t, done)
}

func TestStartsInFolderWithEnvironment(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("uses a POSIX shell")
	}
	dir, err := filepath.EvalSymlinks(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	opts := shell(`pwd -P; echo "term=$TERM"`)
	opts.Dir = dir
	opts.Env = Environment("1.2.3", "t0ken", "")
	_, out, done := run(t, context.Background(), opts)
	waitExit(t, done)
	if !strings.Contains(out.String(), dir) || !strings.Contains(out.String(), "term=xterm-256color") {
		t.Fatalf("output %q, want folder %s and TERM", out.String(), dir)
	}
}

func TestMergeEnv(t *testing.T) {
	got := mergeEnv([]string{"A=1", "TERM=dumb", "B=2"}, []string{"TERM=xterm-256color"})
	want := []string{"A=1", "B=2", "TERM=xterm-256color"}
	if strings.Join(got, ",") != strings.Join(want, ",") {
		t.Fatalf("got %v, want %v", got, want)
	}
}
