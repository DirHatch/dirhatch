// SPDX-License-Identifier: MPL-2.0

// Package testsshd is a small SSH server for tests: password, public key,
// and keyboard-interactive login, SFTP, port forwarding (for ProxyJump), and
// shells and commands (with the user's $SHELL, in the root folder, which is
// also HOME). It is not part of the shipped app.
package testsshd

import (
	"crypto/ed25519"
	"crypto/rand"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"sync"
	"sync/atomic"
	"time"

	pty "github.com/aymanbagabas/go-pty"
	"github.com/pkg/sftp"
	"golang.org/x/crypto/ssh"

	"github.com/DirHatch/dirhatch/core/internal/terminal"
)

// Options configures a server. Leave a login method empty to turn it off.
type Options struct {
	User                string
	Password            string
	AuthorizedKeys      []ssh.PublicKey
	KeyboardInteractive string // answer to the single question "Code: "
	// Root is the folder SFTP starts in (the user's "home").
	Root string
	// SFTPServer, if set, is an SFTP server program (such as OpenSSH's
	// sftp-server) that serves the sftp subsystem instead of the built-in
	// one, which has no copy-data.
	SFTPServer string
	// HostKey, or a new ed25519 key if nil.
	HostKey ssh.Signer
}

// Server is a running test server.
type Server struct {
	Addr    string
	HostKey ssh.Signer

	listener   net.Listener
	config     *ssh.ServerConfig
	root       string
	sftpServer string
	wg         sync.WaitGroup
	mu         sync.Mutex
	conns      map[*ssh.ServerConn]bool
	sessions   map[ssh.Channel]bool
	closed     atomic.Bool

	// Logins counts successful logins.
	Logins atomic.Int32
	// Forwards counts direct-tcpip channels (used by ProxyJump).
	Forwards atomic.Int32
}

// Start listens on a free port on 127.0.0.1.
func Start(opts Options) (*Server, error) {
	hostKey := opts.HostKey
	if hostKey == nil {
		_, priv, err := ed25519.GenerateKey(rand.Reader)
		if err != nil {
			return nil, err
		}
		if hostKey, err = ssh.NewSignerFromKey(priv); err != nil {
			return nil, err
		}
	}

	config := &ssh.ServerConfig{}
	checkUser := func(c ssh.ConnMetadata) error {
		if opts.User != "" && c.User() != opts.User {
			return fmt.Errorf("unknown user %q", c.User())
		}
		return nil
	}
	if opts.Password != "" {
		config.PasswordCallback = func(c ssh.ConnMetadata, password []byte) (*ssh.Permissions, error) {
			if err := checkUser(c); err != nil {
				return nil, err
			}
			if string(password) != opts.Password {
				return nil, errors.New("wrong password")
			}
			return nil, nil
		}
	}
	if len(opts.AuthorizedKeys) > 0 {
		config.PublicKeyCallback = func(c ssh.ConnMetadata, key ssh.PublicKey) (*ssh.Permissions, error) {
			if err := checkUser(c); err != nil {
				return nil, err
			}
			for _, k := range opts.AuthorizedKeys {
				if string(k.Marshal()) == string(key.Marshal()) {
					return nil, nil
				}
			}
			return nil, errors.New("key not authorized")
		}
	}
	if opts.KeyboardInteractive != "" {
		config.KeyboardInteractiveCallback = func(c ssh.ConnMetadata, client ssh.KeyboardInteractiveChallenge) (*ssh.Permissions, error) {
			if err := checkUser(c); err != nil {
				return nil, err
			}
			answers, err := client("", "Two-step login", []string{"Code: "}, []bool{false})
			if err != nil {
				return nil, err
			}
			if len(answers) != 1 || answers[0] != opts.KeyboardInteractive {
				return nil, errors.New("wrong code")
			}
			return nil, nil
		}
	}
	config.AddHostKey(hostKey)

	listener, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		return nil, err
	}
	s := &Server{
		Addr:       listener.Addr().String(),
		HostKey:    hostKey,
		listener:   listener,
		config:     config,
		root:       opts.Root,
		sftpServer: opts.SFTPServer,
		conns:      make(map[*ssh.ServerConn]bool),
		sessions:   make(map[ssh.Channel]bool),
	}
	s.wg.Add(1)
	go s.accept()
	return s, nil
}

// Port returns the port the server listens on.
func (s *Server) Port() int {
	return s.listener.Addr().(*net.TCPAddr).Port
}

// DropConnections closes all client connections, like a network failure.
func (s *Server) DropConnections() {
	s.mu.Lock()
	defer s.mu.Unlock()
	for c := range s.conns {
		c.Close()
	}
}

// DropConnectionsSessionsFirst closes the session channels (shells end
// without an exit status), then, after delay, the connections: the order in
// which a client may notice a server going away.
func (s *Server) DropConnectionsSessionsFirst(delay time.Duration) {
	s.mu.Lock()
	for ch := range s.sessions {
		ch.Close()
	}
	s.mu.Unlock()
	time.Sleep(delay)
	s.DropConnections()
}

// Close stops the server and closes all connections.
func (s *Server) Close() {
	s.closed.Store(true)
	s.listener.Close()
	s.DropConnections()
	s.wg.Wait()
}

func (s *Server) accept() {
	defer s.wg.Done()
	for {
		nc, err := s.listener.Accept()
		if err != nil {
			return
		}
		s.wg.Add(1)
		go func() {
			defer s.wg.Done()
			s.serve(nc)
		}()
	}
}

func (s *Server) serve(nc net.Conn) {
	conn, channels, requests, err := ssh.NewServerConn(nc, s.config)
	if err != nil {
		nc.Close()
		return
	}
	s.Logins.Add(1)
	s.mu.Lock()
	if s.closed.Load() {
		s.mu.Unlock()
		conn.Close()
		return
	}
	s.conns[conn] = true
	s.mu.Unlock()
	defer func() {
		s.mu.Lock()
		delete(s.conns, conn)
		s.mu.Unlock()
		conn.Close()
	}()

	go replyToGlobalRequests(requests)
	agent := &agentForwarding{conn: conn}
	defer agent.stop()
	for nch := range channels {
		switch nch.ChannelType() {
		case "session":
			go s.session(agent, nch)
		case "direct-tcpip":
			go s.forward(nch)
		default:
			nch.Reject(ssh.UnknownChannelType, "unsupported")
		}
	}
}

// replyToGlobalRequests answers keepalives (and everything else) with true.
func replyToGlobalRequests(requests <-chan *ssh.Request) {
	for r := range requests {
		if r.WantReply {
			r.Reply(true, nil)
		}
	}
}

func (s *Server) session(agent *agentForwarding, nch ssh.NewChannel) {
	ch, requests, err := nch.Accept()
	if err != nil {
		return
	}
	defer ch.Close()
	s.mu.Lock()
	s.sessions[ch] = true
	s.mu.Unlock()
	defer func() {
		s.mu.Lock()
		delete(s.sessions, ch)
		s.mu.Unlock()
	}()

	var (
		env        []string
		term       string
		cols, rows uint32
		hasPty     bool
		noFlow     bool
		resize     func(cols, rows uint32)
	)
	for r := range requests {
		switch r.Type {
		case "subsystem":
			if len(r.Payload) > 4 && string(r.Payload[4:]) == "sftp" {
				r.Reply(true, nil)
				if s.sftpServer != "" {
					s.runSFTPServer(ch)
					return
				}
				var opts []sftp.ServerOption
				if s.root != "" {
					opts = append(opts, sftp.WithServerWorkingDirectory(s.root))
				}
				server, err := sftp.NewServer(ch, opts...)
				if err != nil {
					return
				}
				server.Serve()
				// Like sshd: clients such as scp check the exit status.
				sendExit(ch, nil)
				server.Close()
				return
			}
		case "pty-req":
			var req struct {
				Term             string
				Cols, Rows, W, H uint32
				Modes            string
			}
			if ssh.Unmarshal(r.Payload, &req) == nil {
				term, cols, rows, hasPty = req.Term, req.Cols, req.Rows, true
				noFlow = ixonOff(req.Modes)
				r.Reply(true, nil)
				continue
			}
		case "env":
			var req struct{ Name, Value string }
			if ssh.Unmarshal(r.Payload, &req) == nil {
				env = append(env, req.Name+"="+req.Value)
				r.Reply(true, nil)
				continue
			}
		case "auth-agent-req@openssh.com":
			if agent.request() {
				r.Reply(true, nil)
				continue
			}
		case "window-change":
			var req struct{ Cols, Rows, W, H uint32 }
			if ssh.Unmarshal(r.Payload, &req) == nil && resize != nil {
				resize(req.Cols, req.Rows)
			}
			continue
		case "shell", "exec":
			command := ""
			if r.Type == "exec" {
				var req struct{ Command string }
				if ssh.Unmarshal(r.Payload, &req) != nil {
					break
				}
				command = req.Command
			}
			r.Reply(true, nil)
			if term != "" {
				env = append(env, "TERM="+term)
			}
			if socket := agent.socket(); socket != "" {
				env = append(env, "SSH_AUTH_SOCK="+socket)
			}
			if hasPty {
				resize = s.runInPty(ch, command, env, cols, rows, noFlow)
			} else {
				go s.run(ch, command, env)
			}
			continue
		}
		if r.WantReply {
			r.Reply(false, nil)
		}
	}
}

// shellCommand runs command like sshd: with the user's shell, in the root
// folder, with HOME set to it.
func (s *Server) shellCommand(command string, env []string) (string, []string, []string) {
	shell := os.Getenv("SHELL")
	if shell == "" {
		shell = "/bin/sh"
	}
	args := []string{"-l"}
	if command != "" {
		args = []string{"-c", command}
	}
	environment := append(os.Environ(), env...)
	if s.root != "" {
		environment = append(environment, "HOME="+s.root)
	}
	return shell, args, environment
}

// runSFTPServer serves the sftp subsystem with Options.SFTPServer, which
// starts in the root folder.
func (s *Server) runSFTPServer(ch ssh.Channel) {
	var args []string
	if s.root != "" {
		args = append(args, "-d", s.root)
	}
	cmd := exec.Command(s.sftpServer, args...)
	cmd.Dir = s.root
	cmd.Stdin, cmd.Stdout = ch, ch
	sendExit(ch, cmd.Run())
}

func (s *Server) run(ch ssh.Channel, command string, env []string) {
	shell, args, environment := s.shellCommand(command, env)
	cmd := exec.Command(shell, args...)
	cmd.Env = environment
	cmd.Dir = s.root
	cmd.Stdout = ch
	cmd.Stderr = ch.Stderr()
	// A pipe, not the channel itself: the client may keep its input open
	// until it gets the exit status (rsync does), and Wait must not wait
	// for that input to end.
	stdin, err := cmd.StdinPipe()
	if err == nil {
		err = cmd.Start()
	}
	if err != nil {
		sendExit(ch, err)
		return
	}
	go func() {
		io.Copy(stdin, ch)
		stdin.Close()
	}()
	sendExit(ch, cmd.Wait())
}

// runInPty starts the command in a pseudo-terminal and returns a function
// that resizes it. The channel closes when the command exits.
func (s *Server) runInPty(ch ssh.Channel, command string, env []string, cols, rows uint32, noFlow bool) func(cols, rows uint32) {
	p, err := pty.New()
	if err != nil {
		sendExit(ch, err)
		return nil
	}
	p.Resize(int(max(cols, 1)), int(max(rows, 1)))
	if up, ok := p.(pty.UnixPty); ok && noFlow {
		terminal.DisableFlowControl(up.Slave())
	}
	shell, args, environment := s.shellCommand(command, env)
	cmd := p.Command(shell, args...)
	cmd.Env = environment
	cmd.Dir = s.root
	if err := cmd.Start(); err != nil {
		p.Close()
		sendExit(ch, err)
		return nil
	}
	if up, ok := p.(pty.UnixPty); ok {
		up.Slave().Close()
	}
	go io.Copy(p, ch)
	go func() {
		output := make(chan struct{})
		go func() {
			io.Copy(ch, p)
			close(output)
		}()
		err := cmd.Wait()
		select {
		case <-output:
		case <-time.After(time.Second):
		}
		p.Close()
		sendExit(ch, err)
	}()
	return func(cols, rows uint32) { p.Resize(int(cols), int(rows)) }
}

// agentForwarding is a connection's agent forwarding. Like OpenSSH's sshd,
// it is granted once per connection; later requests are denied, and every
// session started after it gets SSH_AUTH_SOCK.
type agentForwarding struct {
	conn    ssh.Conn
	mu      sync.Mutex
	asked   bool
	path    string
	stopper func()
}

func (a *agentForwarding) request() bool {
	a.mu.Lock()
	defer a.mu.Unlock()
	if a.asked {
		return false
	}
	a.asked = true
	socket, stop, err := agentSocket(a.conn)
	if err != nil {
		return false
	}
	a.path, a.stopper = socket, stop
	return true
}

func (a *agentForwarding) socket() string {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.path
}

func (a *agentForwarding) stop() {
	a.mu.Lock()
	defer a.mu.Unlock()
	if a.stopper != nil {
		a.stopper()
	}
}

// agentSocket makes a Unix socket for agent forwarding, like sshd: each
// connection to it goes to the client's agent over a new
// auth-agent@openssh.com channel.
func agentSocket(conn ssh.Conn) (string, func(), error) {
	// Unix socket paths are short: keep it out of long folders.
	dir, err := os.MkdirTemp("", "dha")
	if err != nil {
		return "", nil, err
	}
	socket := filepath.Join(dir, "agent")
	listener, err := net.Listen("unix", socket)
	if err != nil {
		os.RemoveAll(dir)
		return "", nil, err
	}
	go func() {
		for {
			local, err := listener.Accept()
			if err != nil {
				return
			}
			go func() {
				defer local.Close()
				ch, requests, err := conn.OpenChannel("auth-agent@openssh.com", nil)
				if err != nil {
					return
				}
				defer ch.Close()
				go ssh.DiscardRequests(requests)
				go func() {
					io.Copy(ch, local)
					ch.CloseWrite()
				}()
				io.Copy(local, ch)
			}()
		}
	}()
	return socket, func() {
		listener.Close()
		os.RemoveAll(dir)
	}, nil
}

// ixonOff reports whether pty-req terminal modes turn off XON/XOFF flow
// control. Modes are opcode bytes, each followed by a uint32 value, up to
// TTY_OP_END (0); opcodes from 160 on have no defined meaning.
func ixonOff(modes string) bool {
	b := []byte(modes)
	for len(b) >= 5 && b[0] != 0 && b[0] < 160 {
		if b[0] == ssh.IXON {
			return binary.BigEndian.Uint32(b[1:5]) == 0
		}
		b = b[5:]
	}
	return false
}

func sendExit(ch ssh.Channel, err error) {
	code := uint32(0)
	var exitErr *exec.ExitError
	if errors.As(err, &exitErr) {
		code = uint32(exitErr.ExitCode())
	} else if err != nil {
		code = 255
	}
	ch.SendRequest("exit-status", false, ssh.Marshal(struct{ Code uint32 }{code}))
	ch.Close()
}

func (s *Server) forward(nch ssh.NewChannel) {
	payload := nch.ExtraData()
	host, rest, ok := readString(payload)
	if !ok || len(rest) < 4 {
		nch.Reject(ssh.ConnectionFailed, "bad request")
		return
	}
	port := binary.BigEndian.Uint32(rest)
	target, err := net.Dial("tcp", net.JoinHostPort(host, fmt.Sprint(port)))
	if err != nil {
		nch.Reject(ssh.ConnectionFailed, err.Error())
		return
	}
	ch, requests, err := nch.Accept()
	if err != nil {
		target.Close()
		return
	}
	s.Forwards.Add(1)
	go ssh.DiscardRequests(requests)
	go func() {
		io.Copy(target, ch)
		target.Close()
	}()
	io.Copy(ch, target)
	ch.Close()
}

func readString(b []byte) (string, []byte, bool) {
	if len(b) < 4 {
		return "", nil, false
	}
	n := binary.BigEndian.Uint32(b)
	if uint32(len(b)-4) < n {
		return "", nil, false
	}
	return string(b[4 : 4+n]), b[4+n:], true
}
