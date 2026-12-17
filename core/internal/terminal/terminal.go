// SPDX-License-Identifier: MPL-2.0

// Package terminal runs a shell in a pseudo-terminal (PTY on macOS and Linux,
// ConPTY on Windows).
package terminal

import (
	"context"
	"crypto/rand"
	"errors"
	"io"
	"os"
	"os/exec"
	"runtime"
	"strings"
	"sync"
	"time"

	pty "github.com/aymanbagabas/go-pty"
)

// Options describes the shell to start.
type Options struct {
	// Program and Args to run. Empty Program means the user's default shell.
	Program string
	Args    []string
	// Dir is the folder to start in. Empty means the home folder.
	Dir string
	// Env is added to the core's environment.
	Env        []string
	Cols, Rows int
	// ShellIntegration adds hooks to zsh and bash that report the current
	// folder and mark the prompt.
	ShellIntegration bool
}

// Session is one running shell.
type Session struct {
	pty          pty.Pty
	cmd          *pty.Cmd
	program      string
	manualScript string

	closeOnce sync.Once
	input     *InputQueue
}

var _ Shell = (*Session)(nil)

// DefaultShell returns the user's shell and its arguments.
func DefaultShell() (string, []string) {
	if runtime.GOOS == "windows" {
		for _, name := range []string{"pwsh.exe", "powershell.exe"} {
			if path, err := exec.LookPath(name); err == nil {
				return path, []string{"-NoLogo"}
			}
		}
		if comspec := os.Getenv("COMSPEC"); comspec != "" {
			return comspec, nil
		}
		return "cmd.exe", nil
	}
	shell := os.Getenv("SHELL")
	if shell == "" {
		shell = "/bin/sh"
	}
	if runtime.GOOS == "darwin" {
		// Like Terminal.app: a login shell sets up PATH even when the app
		// was started from Finder.
		return shell, []string{"-l"}
	}
	return shell, nil
}

// NewToken returns a random token for Environment.
func NewToken() string { return rand.Text() }

// Environment returns the variables that every local terminal gets. The
// hooks hand a plain `ssh host` to DirHatch with sshToken, and add token to
// their prompt marks: both show that the text comes from this shell, and not
// from a program or a server that printed it. An empty token is left out.
func Environment(version, sshToken, token string) []string {
	env := []string{
		"TERM=xterm-256color",
		"COLORTERM=truecolor",
		"TERM_PROGRAM=DirHatch",
		"TERM_PROGRAM_VERSION=" + version,
		"DIRHATCH_SSH=" + sshToken,
	}
	if token != "" {
		env = append(env, "DIRHATCH_TOKEN="+token)
	}
	// A root shell can serve SFTP with the core if no system sftp-server
	// exists (see lend.sh).
	if core, err := os.Executable(); err == nil {
		env = append(env, "DIRHATCH_CORE="+core)
	}
	return env
}

// Start starts the shell.
func Start(opts Options) (*Session, error) {
	program, args := opts.Program, opts.Args
	if program == "" {
		program, args = DefaultShell()
	}
	// go-pty does not search PATH on Windows: resolve bare names here.
	if !strings.ContainsAny(program, `/\`) {
		path, err := exec.LookPath(program)
		if err != nil {
			return nil, err
		}
		program = path
	}
	dir := opts.Dir
	if dir == "" {
		dir, _ = os.UserHomeDir()
	}
	env := opts.Env
	var manual string
	if opts.ShellIntegration {
		if in, ok := shellIntegration(program, args); ok {
			args = in.args
			env = append(append([]string(nil), env...), in.env...)
			manual = in.manualScript
		}
	}

	p, err := pty.New()
	if err != nil {
		return nil, err
	}
	if err := p.Resize(max(opts.Cols, 1), max(opts.Rows, 1)); err != nil {
		p.Close()
		return nil, err
	}
	if up, ok := p.(pty.UnixPty); ok {
		_ = DisableFlowControl(up.Slave())
	}
	cmd := p.Command(program, args...)
	cmd.Dir = dir
	cmd.Env = mergeEnv(os.Environ(), env)
	if err := cmd.Start(); err != nil {
		p.Close()
		return nil, err
	}
	// The shell has its own copy of the terminal's child end. Closing ours
	// lets reads end once the shell and its children are gone.
	if up, ok := p.(pty.UnixPty); ok {
		_ = up.Slave().Close()
	}

	return &Session{pty: p, cmd: cmd, program: program, manualScript: manual, input: NewInputQueue(p)}, nil
}

// Program returns the program that was started.
func (s *Session) Program() string { return s.program }

// IntegrationScript returns a script that adds the DirHatch hooks to a zsh or
// bash started inside the terminal, or "" if the shell has no hooks.
func (s *Session) IntegrationScript() string { return s.manualScript }

// Write queues input for the shell. It never blocks, and input is written in
// the order it was queued.
func (s *Session) Write(data []byte) {
	s.input.Write(data)
}

// Resize changes the terminal size.
func (s *Session) Resize(cols, rows int) error {
	return s.pty.Resize(max(cols, 1), max(rows, 1))
}

// Run copies the shell's output to output until the shell exits or ctx is
// cancelled, then closes the terminal. It returns the exit code, or -1 if the
// shell was killed.
func (s *Session) Run(ctx context.Context, output func([]byte)) int {
	readDone := make(chan struct{})
	go func() {
		defer close(readDone)
		buf := make([]byte, 64*1024)
		for {
			n, err := s.pty.Read(buf)
			if n > 0 {
				output(append([]byte(nil), buf[:n]...))
			}
			if err != nil {
				return
			}
		}
	}()

	waitDone := make(chan error, 1)
	go func() { waitDone <- s.cmd.Wait() }()

	var waitErr error
	select {
	case waitErr = <-waitDone:
	case <-ctx.Done():
		if s.cmd.Process != nil {
			_ = s.cmd.Process.Kill()
		}
		waitErr = <-waitDone
	}

	// ConPTY keeps its output pipe open until it is closed. On Unix, output
	// still buffered in the PTY is read first; background jobs that keep the
	// terminal open must not block us forever.
	if runtime.GOOS == "windows" {
		s.close()
	}
	select {
	case <-readDone:
	case <-time.After(time.Second):
	}
	s.close()
	// A read blocked on a closed PTY may not wake up on every system. Do not
	// wait for it forever.
	select {
	case <-readDone:
	case <-time.After(2 * time.Second):
	}

	return exitCode(waitErr, ctx.Err() != nil)
}

func (s *Session) close() {
	s.closeOnce.Do(func() {
		s.input.Close()
		_ = s.pty.Close()
	})
}

func exitCode(err error, killed bool) int {
	if killed {
		return -1
	}
	if err == nil {
		return 0
	}
	var exitErr *exec.ExitError
	if errors.As(err, &exitErr) {
		return exitErr.ExitCode()
	}
	if errors.Is(err, io.EOF) {
		return 0
	}
	return -1
}

// mergeEnv returns base with the variables in extra added or replaced.
func mergeEnv(base, extra []string) []string {
	keys := make(map[string]bool, len(extra))
	for _, kv := range extra {
		keys[envKey(kv)] = true
	}
	merged := make([]string, 0, len(base)+len(extra))
	for _, kv := range base {
		if !keys[envKey(kv)] {
			merged = append(merged, kv)
		}
	}
	return append(merged, extra...)
}

func envKey(kv string) string {
	key, _, _ := strings.Cut(kv, "=")
	if runtime.GOOS == "windows" {
		return strings.ToUpper(key)
	}
	return key
}
