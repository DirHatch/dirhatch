// SPDX-License-Identifier: MPL-2.0

package remote

import (
	"context"
	"errors"
	"fmt"
	"net"
	"strings"
	"sync"
	"time"

	"github.com/pkg/sftp"
	"golang.org/x/crypto/ssh"
)

// Connection is an open SSH connection with an SFTP session.
type Connection struct {
	Target Target
	// Home is the folder SFTP starts in, usually the user's home.
	Home string

	client *ssh.Client // nil for a lend from a root shell (see lend.go)
	sftp   *sftp.Client
	hops   []*ssh.Client // jump hosts, closed with the connection
	// closePipes closes a lend's pipes.
	closePipes func()

	closeOnce sync.Once
	lost      chan struct{} // closed when the connection ends
	agentOnce sync.Once
	// agentMu guards agentForwarded: sshd forwards the agent once per
	// connection, and every later session gets SSH_AUTH_SOCK by itself.
	agentMu        sync.Mutex
	agentForwarded bool
	// copyAgentMu guards directCopies and copyAgentChannels. Without
	// ForwardAgent, the server may use the agent only while a direct copy
	// runs (see allowAgent).
	copyAgentMu       sync.Mutex
	directCopies      int
	copyAgentChannels map[ssh.Channel]struct{}
	// hostKey is the server's key, as checked when connecting.
	hostKey ssh.PublicKey
	// trusted, trustedGroups: see Trusted and TrustedGroups.
	trusted       []uint32
	trustedGroups []uint32
	// localLend: a lend from a root shell on this computer.
	localLend bool
}

// SFTP returns the SFTP client.
func (c *Connection) SFTP() *sftp.Client { return c.sftp }

// Lost reports whether the connection has ended.
func (c *Connection) Lost() bool {
	select {
	case <-c.lost:
		return true
	default:
		return false
	}
}

// Close ends the connection and the jump connections.
func (c *Connection) Close() {
	c.closeOnce.Do(func() {
		if c.sftp != nil {
			c.sftp.Close()
		}
		if c.closePipes != nil {
			c.closePipes()
		}
		if c.client != nil {
			c.client.Close()
		}
		for i := len(c.hops) - 1; i >= 0; i-- {
			c.hops[i].Close()
		}
	})
}

// Connect opens a connection to dest, through its jump hosts. prompt asks
// the user for passwords, passphrases, and new host keys.
func Connect(ctx context.Context, cfg *Config, dest Destination, prompt Prompter) (*Connection, error) {
	target, err := cfg.Resolve(dest)
	if err != nil {
		return nil, &Error{Code: CodeConnectFailed, Err: err}
	}

	var hops []*ssh.Client
	closeHops := func() {
		for i := len(hops) - 1; i >= 0; i-- {
			hops[i].Close()
		}
	}
	var previous *ssh.Client
	for _, jump := range target.ProxyJump {
		jd, err := ParseDestination(jump)
		if err != nil {
			closeHops()
			return nil, &Error{Code: CodeConnectFailed, Err: fmt.Errorf("ProxyJump %q: %w", jump, err)}
		}
		jt, err := cfg.Resolve(jd)
		if err != nil {
			closeHops()
			return nil, &Error{Code: CodeConnectFailed, Err: err}
		}
		client, _, err := dialHop(ctx, previous, jt, prompt)
		if err != nil {
			closeHops()
			return nil, err
		}
		hops = append(hops, client)
		previous = client
	}

	client, hostKey, err := dialHop(ctx, previous, target, prompt)
	if err != nil {
		closeHops()
		return nil, err
	}
	sftpClient, err := sftp.NewClient(client)
	if err != nil {
		client.Close()
		closeHops()
		return nil, &Error{Code: CodeConnectFailed, Err: fmt.Errorf("starting SFTP on %s: %w", target.Label(), err)}
	}
	home, err := sftpClient.Getwd()
	if err != nil || home == "" {
		home = "/"
	}

	c := &Connection{Target: target, Home: home, client: client, sftp: sftpClient, hops: hops,
		lost: make(chan struct{}), hostKey: hostKey}
	go func() {
		client.Wait()
		close(c.lost)
		c.Close()
	}()
	go c.keepAlive(target.ServerAliveInterval)
	c.decideForwardAgent(ctx, dest.ForwardAgent, prompt)
	return c, nil
}

// decideForwardAgent asks the user whether to forward the agent to a server
// whose ForwardAgent is not in the config, unless answer already says.
// Only when a local agent is running: otherwise there is nothing to forward.
func (c *Connection) decideForwardAgent(ctx context.Context, answer string, prompt Prompter) {
	if c.Target.ForwardAgentSet {
		return
	}
	switch answer {
	case "yes":
		c.Target.ForwardAgent = true
		return
	case "no":
		return
	}
	if c.Target.IdentityAgent == "none" && c.Target.ForwardAgentSocket == "" {
		return
	}
	agentConn := dialAgent(c.agentAddress())
	if agentConn == nil {
		return
	}
	agentConn.Close()
	reply, err := prompt(ctx, Prompt{
		Kind: PromptForwardAgent,
		Host: c.Target.Label(),
		Message: fmt.Sprintf("Forward your SSH agent to %s?\n\nPrograms on the server (and its "+
			"administrators) can then use your SSH keys while DirHatch is connected, for example "+
			"for git or ssh in the server's terminal.", c.Target.Label()),
	})
	c.Target.ForwardAgent = err == nil && reply == "yes"
}

// dialHop connects to target directly or, if via is set, through it. It
// returns the server's host key too.
func dialHop(ctx context.Context, via *ssh.Client, target Target, prompt Prompter) (*ssh.Client, ssh.PublicKey, error) {
	address := target.Address()

	var conn net.Conn
	var err error
	var hostKey ssh.PublicKey
	dialCtx, cancel := context.WithTimeout(ctx, target.ConnectTimeout)
	defer cancel()
	if via == nil {
		var d net.Dialer
		conn, err = d.DialContext(dialCtx, "tcp", address)
	} else {
		conn, err = via.DialContext(dialCtx, "tcp", address)
	}
	if err != nil {
		if ctx.Err() != nil {
			return nil, nil, ErrCancelled
		}
		return nil, nil, &Error{Code: CodeConnectFailed, Err: fmt.Errorf("connecting to %s: %w", address, err)}
	}

	checker, err := newHostKeyChecker(ctx, target, prompt)
	if err != nil {
		conn.Close()
		return nil, nil, err
	}
	methods, closeAgent := authMethods(ctx, target, prompt)
	defer closeAgent()
	config := &ssh.ClientConfig{
		User: target.User,
		Auth: methods,
		HostKeyCallback: func(address string, remote net.Addr, key ssh.PublicKey) error {
			err := checker.check(address, remote, key)
			if err == nil {
				hostKey = key
			}
			return err
		},
		HostKeyAlgorithms: checker.algorithms(address),
	}

	// The handshake may wait for the user (passwords): no timeout, but it
	// stops when ctx is cancelled.
	type result struct {
		client *ssh.Client
		err    error
	}
	done := make(chan result, 1)
	go func() {
		sshConn, channels, requests, err := ssh.NewClientConn(conn, address, config)
		if err != nil {
			done <- result{err: err}
			return
		}
		done <- result{client: ssh.NewClient(sshConn, channels, requests)}
	}()
	select {
	case r := <-done:
		if r.err != nil {
			conn.Close()
			return nil, nil, handshakeError(ctx, target, r.err)
		}
		return r.client, hostKey, nil
	case <-ctx.Done():
		conn.Close()
		if r := <-done; r.client != nil {
			r.client.Close()
		}
		return nil, nil, ErrCancelled
	}
}

func handshakeError(ctx context.Context, target Target, err error) error {
	var remoteErr *Error
	if errors.As(err, &remoteErr) {
		return remoteErr
	}
	if ctx.Err() != nil {
		return ErrCancelled
	}
	if isAuthFailure(err) {
		return &Error{Code: CodeAuthFailed, Err: fmt.Errorf("%s: %w", target.Label(), err)}
	}
	return &Error{Code: CodeConnectFailed, Err: fmt.Errorf("%s: %w", target.Label(), err)}
}

func isAuthFailure(err error) bool {
	// x/crypto reports a failed login only as text.
	return err != nil && strings.Contains(err.Error(), "unable to authenticate")
}

// keepAlive closes the connection when the server stops answering, after
// ServerAliveCountMax (3) missed answers, like OpenSSH.
func (c *Connection) keepAlive(interval time.Duration) {
	ticker := time.NewTicker(interval)
	defer ticker.Stop()
	missed := 0
	for {
		select {
		case <-c.lost:
			return
		case <-ticker.C:
		}
		answered := make(chan error, 1)
		go func() {
			_, _, err := c.client.SendRequest("keepalive@openssh.com", true, nil)
			answered <- err
		}()
		select {
		case err := <-answered:
			if err != nil {
				c.Close()
				return
			}
			missed = 0
		case <-time.After(interval):
			missed++
			if missed >= 3 {
				c.Close()
				return
			}
		case <-c.lost:
			return
		}
	}
}
