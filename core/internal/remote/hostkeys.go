// SPDX-License-Identifier: MPL-2.0

package remote

import (
	"bytes"
	"context"
	"crypto/ed25519"
	"errors"
	"fmt"
	"net"
	"os"
	"path/filepath"
	"runtime"
	"strings"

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
	if len(keyErr.Want) > 0 {
		return h.changed(address, key, keyErr.Want)
	}
	fingerprint := ssh.FingerprintSHA256(key)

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

// changed handles a server key that differs from the known keys of the host.
// It never connects with the new key as it is: this may be an attack. The
// user may replace the old keys, like "ssh-keygen -R" and a new connection
// would, unless StrictHostKeyChecking is yes or an old key cannot be removed.
func (h *hostKeyChecker) changed(address string, key ssh.PublicKey, old []knownhosts.KnownKey) error {
	fingerprint := ssh.FingerprintSHA256(key)
	known := old[0]
	refused := &Error{Code: CodeHostKeyChanged, Err: fmt.Errorf(
		"the host key of %s changed: it is now %s %s, but %s line %d has %s %s",
		address, key.Type(), fingerprint, known.Filename, known.Line, known.Key.Type(),
		ssh.FingerprintSHA256(known.Key))}
	if h.target.StrictHostKeyChecking == "yes" || h.removeKnownKeys(old, false) != nil {
		return refused
	}

	var b strings.Builder
	fmt.Fprintf(&b, "The host key of %s has changed.\nNew %s key fingerprint: %s.", address, key.Type(), fingerprint)
	for _, k := range old {
		fmt.Fprintf(&b, "\nOld %s key fingerprint: %s (%s line %d).",
			k.Key.Type(), ssh.FingerprintSHA256(k.Key), k.Filename, k.Line)
	}
	answer, err := h.prompt(h.ctx, Prompt{
		Kind:        PromptHostKeyChanged,
		Host:        h.target.Label(),
		KeyType:     key.Type(),
		Fingerprint: fingerprint,
		Message:     b.String(),
	})
	if h.ctx.Err() != nil {
		return ErrCancelled
	}
	if errors.Is(err, ErrCancelled) || (err == nil && answer != "yes") {
		return refused
	}
	if err != nil {
		return err
	}
	if err := h.removeKnownKeys(old, true); err != nil {
		return &Error{Code: CodeConnectFailed, Err: fmt.Errorf("removing the old host key: %w", err)}
	}
	return h.remember(address, key)
}

// removeKnownKeys removes the lines of the keys from the user's known_hosts
// files and keeps the old file as "<file>.old", like "ssh-keygen -R". With
// write false it only checks that it can: every line must still hold its
// plain key (not @cert-authority), in a user known_hosts file.
func (h *hostKeyChecker) removeKnownKeys(keys []knownhosts.KnownKey, write bool) error {
	lines := map[string]map[int]ssh.PublicKey{}
	for _, k := range keys {
		if !containsString(h.target.UserKnownHosts, k.Filename) {
			return fmt.Errorf("%s is not a user known_hosts file", k.Filename)
		}
		if lines[k.Filename] == nil {
			lines[k.Filename] = map[int]ssh.PublicKey{}
		}
		lines[k.Filename][k.Line] = k.Key
	}
	type update struct {
		path      string
		old, kept []byte
		mode      os.FileMode
	}
	var updates []update
	for file, remove := range lines {
		// Write through a symlink, not over it.
		path, err := filepath.EvalSymlinks(file)
		if err != nil {
			return err
		}
		info, err := os.Stat(path)
		if err != nil {
			return err
		}
		data, err := os.ReadFile(path)
		if err != nil {
			return err
		}
		// Line numbers count like knownhosts does: from 1, split at "\n".
		all := bytes.Split(data, []byte("\n"))
		kept := make([][]byte, 0, len(all))
		for i, line := range all {
			want, ok := remove[i+1]
			if !ok {
				kept = append(kept, line)
				continue
			}
			marker, _, got, _, _, err := ssh.ParseKnownHosts(line)
			if err != nil || marker != "" || !bytes.Equal(got.Marshal(), want.Marshal()) {
				return fmt.Errorf("%s line %d is not the key that was checked", file, i+1)
			}
			delete(remove, i+1)
		}
		if len(remove) > 0 {
			return fmt.Errorf("%s is shorter than expected", file)
		}
		updates = append(updates, update{path: path, old: data, kept: bytes.Join(kept, []byte("\n")), mode: info.Mode().Perm()})
	}
	if !write {
		return nil
	}
	for _, u := range updates {
		if err := os.WriteFile(u.path+".old", u.old, 0o600); err != nil {
			return err
		}
		if err := writeFileAtomic(u.path, u.kept, u.mode); err != nil {
			return err
		}
	}
	return nil
}

// writeFileAtomic replaces the file, so a crash never leaves half of it.
func writeFileAtomic(path string, data []byte, mode os.FileMode) error {
	tmp, err := os.CreateTemp(filepath.Dir(path), "."+filepath.Base(path)+"-*")
	if err != nil {
		return err
	}
	// Fails after the rename, when the temporary file is gone: nothing to do.
	defer func() { _ = os.Remove(tmp.Name()) }()
	if _, err := tmp.Write(data); err != nil {
		_ = tmp.Close()
		return err
	}
	if err := tmp.Chmod(mode); err != nil && runtime.GOOS != "windows" {
		_ = tmp.Close()
		return err
	}
	if err := tmp.Close(); err != nil {
		return err
	}
	return os.Rename(tmp.Name(), path)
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
