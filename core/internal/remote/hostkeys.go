// SPDX-License-Identifier: MPL-2.0

package remote

import (
	"context"
	"crypto/ed25519"
	"errors"
	"fmt"
	"net"
	"os"
	"path/filepath"

	"golang.org/x/crypto/ssh"
	"golang.org/x/crypto/ssh/knownhosts"
)

// hostKeyChecker checks server keys against known_hosts files like OpenSSH.
type hostKeyChecker struct {
	target   Target
	prompt   Prompter
	ctx      context.Context
	files    []string // files that exist
	callback ssh.HostKeyCallback
}

func newHostKeyChecker(ctx context.Context, target Target, prompt Prompter) (*hostKeyChecker, error) {
	var files []string
	for _, f := range append(append([]string(nil), target.UserKnownHosts...), target.GlobalKnownHosts...) {
		if _, err := os.Stat(f); err == nil {
			files = append(files, f)
		}
	}
	callback, err := knownhosts.New(files...)
	if err != nil {
		return nil, &Error{Code: CodeConnectFailed, Err: fmt.Errorf("reading known hosts: %w", err)}
	}
	return &hostKeyChecker{target: target, prompt: prompt, ctx: ctx, files: files, callback: callback}, nil
}

// algorithms returns the host key algorithms to ask the server for: the
// types already in known_hosts for this host. Otherwise the server may send
// another type, which would look like a changed key.
func (h *hostKeyChecker) algorithms(address string) []string {
	_, probe, _ := ed25519.GenerateKey(nil)
	signer, _ := ssh.NewSignerFromKey(probe)
	err := h.callback(address, fakeAddr{}, signer.PublicKey())
	var keyErr *knownhosts.KeyError
	if !errors.As(err, &keyErr) || len(keyErr.Want) == 0 {
		return nil
	}
	var algos []string
	seen := map[string]bool{}
	add := func(a string) {
		if !seen[a] {
			seen[a] = true
			algos = append(algos, a)
		}
	}
	for _, known := range keyErr.Want {
		switch t := known.Key.Type(); t {
		case ssh.KeyAlgoRSA:
			add(ssh.KeyAlgoRSASHA512)
			add(ssh.KeyAlgoRSASHA256)
			add(ssh.KeyAlgoRSA)
		default:
			add(t)
		}
	}
	return algos
}

func (h *hostKeyChecker) check(address string, remote net.Addr, key ssh.PublicKey) error {
	err := h.callback(address, remote, key)
	if err == nil {
		return nil
	}
	var revoked *knownhosts.RevokedError
	if errors.As(err, &revoked) {
		return &Error{Code: CodeHostKeyRevoked, Err: fmt.Errorf("the host key of %s is revoked", address)}
	}
	var keyErr *knownhosts.KeyError
	if !errors.As(err, &keyErr) {
		return &Error{Code: CodeConnectFailed, Err: err}
	}
	fingerprint := ssh.FingerprintSHA256(key)
	if len(keyErr.Want) > 0 {
		// Never connect anyway: this may be an attack. The user must remove
		// the old key first (ssh-keygen -R).
		known := keyErr.Want[0]
		return &Error{Code: CodeHostKeyChanged, Err: fmt.Errorf(
			"the host key of %s changed: it is now %s %s, but %s line %d has %s %s",
			address, key.Type(), fingerprint, known.Filename, known.Line, known.Key.Type(),
			ssh.FingerprintSHA256(known.Key))}
	}

	switch h.target.StrictHostKeyChecking {
	case "yes":
		return &Error{Code: CodeHostKeyUnknown, Err: fmt.Errorf(
			"%s is not in known_hosts and StrictHostKeyChecking is yes", address)}
	case "ask":
		answer, err := h.prompt(h.ctx, Prompt{
			Kind:        PromptHostKey,
			Host:        h.target.Label(),
			KeyType:     key.Type(),
			Fingerprint: fingerprint,
			Message: fmt.Sprintf("The authenticity of %s can't be established.\n%s key fingerprint is %s.",
				address, key.Type(), fingerprint),
		})
		if err != nil {
			return err
		}
		if answer != "yes" {
			return &Error{Code: CodeHostKeyRejected, Err: fmt.Errorf("the host key of %s was not accepted", address)}
		}
	}
	return h.remember(address, key)
}

// remember adds the key to the first user known_hosts file.
func (h *hostKeyChecker) remember(address string, key ssh.PublicKey) error {
	if len(h.target.UserKnownHosts) == 0 {
		return nil
	}
	file := h.target.UserKnownHosts[0]
	host := knownhosts.Normalize(address)
	if h.target.HashKnownHosts {
		host = knownhosts.HashHostname(host)
	}
	line := knownhosts.Line([]string{host}, key) + "\n"

	if err := os.MkdirAll(filepath.Dir(file), 0o700); err != nil {
		return &Error{Code: CodeConnectFailed, Err: err}
	}
	f, err := os.OpenFile(file, os.O_RDWR|os.O_CREATE|os.O_APPEND, 0o600)
	if err != nil {
		return &Error{Code: CodeConnectFailed, Err: err}
	}
	defer f.Close()
	// Start on a new line if the file does not end with one.
	if info, err := f.Stat(); err == nil && info.Size() > 0 {
		last := make([]byte, 1)
		if _, err := f.ReadAt(last, info.Size()-1); err == nil && last[0] != '\n' {
			line = "\n" + line
		}
	}
	if _, err := f.WriteString(line); err != nil {
		return &Error{Code: CodeConnectFailed, Err: err}
	}
	// Later connections in this process must see the new key.
	if !containsString(h.files, file) {
		h.files = append(h.files, file)
	}
	if h.callback, err = knownhosts.New(h.files...); err != nil {
		return &Error{Code: CodeConnectFailed, Err: err}
	}
	return nil
}

func containsString(list []string, s string) bool {
	for _, x := range list {
		if x == s {
			return true
		}
	}
	return false
}

type fakeAddr struct{}

func (fakeAddr) Network() string { return "tcp" }
func (fakeAddr) String() string  { return "0.0.0.0:0" }
