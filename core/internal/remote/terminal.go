// SPDX-License-Identifier: MPL-2.0

package remote

import (
	"context"
	"crypto/rand"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"path"
	"strings"
	"sync"
	"time"

	"golang.org/x/crypto/ssh"
	"golang.org/x/crypto/ssh/agent"

	"github.com/DirHatch/dirhatch/core/internal/terminal"
)

// TerminalOptions describes a shell to start on the server.
type TerminalOptions struct {
	Dir        string
	Cols, Rows int
	// Integration uploads the hooks for zsh and bash (to
	// ~/.cache/dirhatch on the server) and starts the shell with them.
	Integration bool
	Version     string
}

// Shell is the user's login shell running on the server.
type Shell struct {
	conn         *Connection
	session      *ssh.Session
	stdout       io.Reader
	input        *terminal.InputQueue
	program      string
	manualScript string
	closeOnce    sync.Once
}

var _ terminal.Shell = (*Shell)(nil)

// OpenTerminal starts the user's login shell on the server in a
// pseudo-terminal.
func (c *Connection) OpenTerminal(ctx context.Context, opts TerminalOptions) (*Shell, error) {
	if c.IsLend() {
		return nil, &Error{Code: CodeConnectFailed, Err: errors.New("a root panel has no terminal of its own")}
	}
	program := c.loginShell(ctx)
	scriptsDir := ""
	if opts.Integration && terminal.SupportsIntegration(program) {
		// Without hooks the shell still works, only panel sync does not.
		scriptsDir, _ = c.installScripts()
	}

	session, err := c.client.NewSession()
	if err != nil {
		return nil, c.terminalError(err)
	}
	c.forwardAgent(session)
	// IXON off: see terminal.DisableFlowControl.
	modes := ssh.TerminalModes{ssh.ECHO: 1, ssh.IXON: 0, ssh.TTY_OP_ISPEED: 38400, ssh.TTY_OP_OSPEED: 38400}
	if err := session.RequestPty("xterm-256color", max(opts.Rows, 1), max(opts.Cols, 1), modes); err != nil {
		session.Close()
		return nil, c.terminalError(err)
	}
	stdin, err := session.StdinPipe()
	if err != nil {
		session.Close()
		return nil, c.terminalError(err)
	}
	stdout, err := session.StdoutPipe()
	if err != nil {
		session.Close()
		return nil, c.terminalError(err)
	}
	// With a pseudo-terminal the server sends errors to standard output.
	session.Stderr = io.Discard

	if command := terminal.RemoteCommand(program, opts.Dir, scriptsDir, opts.Version); command != "" {
		err = session.Start(command)
	} else {
		err = session.Shell()
	}
	if err != nil {
		session.Close()
		return nil, c.terminalError(err)
	}

	s := &Shell{conn: c, session: session, stdout: stdout, input: terminal.NewInputQueue(stdin), program: program}
	if scriptsDir != "" {
		s.manualScript = path.Join(scriptsDir, terminal.ManualScriptName)
	}
	return s, nil
}

// loginShell asks the server for the user's shell.
func (c *Connection) loginShell(ctx context.Context) string {
	session, err := c.client.NewSession()
	if err != nil {
		return "/bin/sh"
	}
	defer session.Close()
	done := make(chan []byte, 1)
	go func() {
		out, _ := session.Output(`printf '%s' "$SHELL"`)
		done <- out
	}()
	select {
	case out := <-done:
		if shell := strings.TrimSpace(string(out)); strings.HasPrefix(shell, "/") {
			return shell
		}
	case <-ctx.Done():
	case <-time.After(10 * time.Second):
	}
	return "/bin/sh"
}

// installScripts uploads the hook scripts to a folder named after their
// content in ~/.cache/dirhatch, unless they are already there.
func (c *Connection) installScripts() (string, error) {
	files, hash, err := terminal.IntegrationFiles()
	if err != nil {
		return "", err
	}
	dir := path.Join(c.Home, ".cache", "dirhatch", "shell-integration", hash)
	if _, err := c.sftp.Stat(path.Join(dir, terminal.ManualScriptName)); err == nil {
		return dir, nil
	}

	// Upload to a temporary folder, then rename, so a half-written folder
	// is never used.
	suffix := make([]byte, 4)
	rand.Read(suffix)
	tmp := dir + ".tmp-" + hex.EncodeToString(suffix)
	files[terminal.ManualScriptName] = []byte(terminal.ManualScript(dir, path.Join))
	for name, data := range files {
		target := path.Join(tmp, name)
		if err := c.sftp.MkdirAll(path.Dir(target)); err != nil {
			c.sftp.RemoveAll(tmp)
			return "", err
		}
		f, err := c.sftp.Create(target)
		if err != nil {
			c.sftp.RemoveAll(tmp)
			return "", err
		}
		_, err = f.Write(data)
		if err == nil {
			err = f.Chmod(terminal.ScriptMode(name))
		}
		if closeErr := f.Close(); err == nil {
			err = closeErr
		}
		if err != nil {
			c.sftp.RemoveAll(tmp)
			return "", err
		}
	}
	if err := c.sftp.Rename(tmp, dir); err != nil {
		c.sftp.RemoveAll(tmp)
		// Another DirHatch may have uploaded the same scripts.
		if _, statErr := c.sftp.Stat(path.Join(dir, terminal.ManualScriptName)); statErr == nil {
			return dir, nil
		}
		return "", err
	}
	return dir, nil
}

func (c *Connection) terminalError(err error) error {
	if c.Lost() {
		return &Error{Code: CodeConnectionLost, Err: err}
	}
	return &Error{Code: CodeConnectFailed, Err: fmt.Errorf("starting a shell on %s: %w", c.Target.Label(), err)}
}

// Program returns the shell that was started.
func (s *Shell) Program() string { return s.program }

// IntegrationScript returns a script on the server that loads the hooks into
// a zsh or bash started inside the terminal, or "".
func (s *Shell) IntegrationScript() string { return s.manualScript }

// Write queues input for the shell.
func (s *Shell) Write(data []byte) { s.input.Write(data) }

// Resize changes the terminal size.
func (s *Shell) Resize(cols, rows int) error {
	return s.session.WindowChange(max(rows, 1), max(cols, 1))
}

// Run copies the shell's output until it exits or ctx is cancelled (then
// the shell is hung up). It returns the exit code, or -1.
func (s *Shell) Run(ctx context.Context, output func([]byte)) int {
	readDone := make(chan struct{})
	go func() {
		defer close(readDone)
		buf := make([]byte, 64*1024)
		for {
			n, err := s.stdout.Read(buf)
			if n > 0 {
				output(append([]byte(nil), buf[:n]...))
			}
			if err != nil {
				return
			}
		}
	}()

	waitDone := make(chan error, 1)
	go func() { waitDone <- s.session.Wait() }()
	var err error
	killed := false
	select {
	case err = <-waitDone:
	case <-ctx.Done():
		killed = true
		s.session.Signal(ssh.SIGHUP)
		s.close()
		select {
		case err = <-waitDone:
		case <-time.After(2 * time.Second):
		}
	}
	select {
	case <-readDone:
	case <-time.After(time.Second):
	}
	s.close()

	// The shell's channel closed without an exit status: the connection is
	// probably ending too. Let it say so, so the caller can tell a lost
	// connection from a shell that exited.
	var missing *ssh.ExitMissingError
	if !killed && errors.As(err, &missing) {
		select {
		case <-s.conn.lost:
		case <-time.After(time.Second):
		}
	}

	var exitErr *ssh.ExitError
	switch {
	case killed:
		return -1
	case err == nil:
		return 0
	case errors.As(err, &exitErr):
		return exitErr.ExitStatus()
	default:
		return -1
	}
}

func (s *Shell) close() {
	s.closeOnce.Do(func() {
		s.input.Close()
		s.session.Close()
	})
}

// forwardAgent lets programs in the session use the local SSH agent, if
// ForwardAgent is on for the server. Each agent connection the server opens
// gets its own connection to the local agent, like OpenSSH does.
func (c *Connection) forwardAgent(session *ssh.Session) {
	if !c.Target.ForwardAgent {
		return
	}
	// A server may refuse; the shell then works without the agent.
	_ = c.requestAgent(session)
}

// requestAgent forwards the local agent to session, whatever ForwardAgent
// says. OpenSSH's sshd accepts this only once per connection (later
// requests are denied) and then gives every new session SSH_AUTH_SOCK, so
// it is asked only once.
func (c *Connection) requestAgent(session *ssh.Session) error {
	c.agentMu.Lock()
	defer c.agentMu.Unlock()
	if c.agentForwarded {
		return nil
	}
	c.agentOnce.Do(func() {
		channels := c.client.HandleChannelOpen(agentChannelType)
		if channels == nil {
			return
		}
		go func() {
			for nch := range channels {
				go c.serveAgentChannel(nch)
			}
		}()
	})
	if err := agent.RequestAgentForwarding(session); err != nil {
		return err
	}
	c.agentForwarded = true
	return nil
}

// agentAddress is the local agent that forwarding uses ("" means
// SSH_AUTH_SOCK, "none" means none).
func (c *Connection) agentAddress() string {
	address := c.Target.ForwardAgentSocket
	if address == "" && c.Target.IdentityAgent != "none" {
		address = c.Target.IdentityAgent
	}
	return address
}

const agentChannelType = "auth-agent@openssh.com"

func (c *Connection) serveAgentChannel(nch ssh.NewChannel) {
	conn := dialAgent(c.agentAddress())
	if conn == nil {
		nch.Reject(ssh.ConnectionFailed, "no SSH agent")
		return
	}
	defer conn.Close()
	ch, requests, err := nch.Accept()
	if err != nil {
		return
	}
	defer ch.Close()
	go ssh.DiscardRequests(requests)
	go func() {
		io.Copy(ch, conn)
		ch.CloseWrite()
	}()
	io.Copy(conn, ch)
}
