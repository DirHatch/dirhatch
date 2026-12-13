// SPDX-License-Identifier: MPL-2.0

package remote

import (
	"context"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"strings"
	"sync"

	"golang.org/x/crypto/ssh"
	"golang.org/x/crypto/ssh/agent"
)

// authMethods returns the login methods in OpenSSH's order: keys (agent
// first, then key files), keyboard-interactive, password. close releases
// the agent connection.
func authMethods(ctx context.Context, target Target, prompt Prompter) (methods []ssh.AuthMethod, close func()) {
	close = func() {}
	var signers []ssh.Signer
	have := map[string]bool{}

	// Public keys of the identity files, to honor IdentitiesOnly.
	files := make(map[string]ssh.PublicKey)
	for _, f := range target.IdentityFiles {
		if pub := identityPublicKey(f); pub != nil {
			files[string(pub.Marshal())] = pub
		}
	}

	if conn := dialAgent(target.IdentityAgent); conn != nil {
		close = func() { conn.Close() }
		if agentSigners, err := agent.NewClient(conn).Signers(); err == nil {
			for _, s := range agentSigners {
				key := string(s.PublicKey().Marshal())
				if target.IdentitiesOnly && files[key] == nil {
					continue
				}
				have[key] = true
				signers = append(signers, s)
			}
		}
	}

	for _, f := range target.IdentityFiles {
		signer := identitySigner(ctx, target, f, prompt)
		if signer == nil || have[string(signer.PublicKey().Marshal())] {
			continue
		}
		have[string(signer.PublicKey().Marshal())] = true
		signers = append(signers, signer)
	}

	if len(signers) > 0 {
		// The client asks the server whether it accepts a key before it
		// signs with it, so passphrases are only asked for useful keys.
		methods = append(methods, ssh.PublicKeys(signers...))
	}
	methods = append(methods,
		ssh.KeyboardInteractive(func(name, instruction string, questions []string, echos []bool) ([]string, error) {
			answers := make([]string, len(questions))
			for i, q := range questions {
				message := strings.TrimSpace(strings.Join([]string{name, instruction, q}, "\n"))
				a, err := prompt(ctx, Prompt{Kind: PromptKeyboardInteractive, Host: target.Label(), Message: message, Echo: echos[i]})
				if err != nil {
					return nil, err
				}
				answers[i] = a
			}
			return answers, nil
		}),
		ssh.RetryableAuthMethod(ssh.PasswordCallback(func() (string, error) {
			return prompt(ctx, Prompt{Kind: PromptPassword, Host: target.Label(),
				Message: fmt.Sprintf("Password for %s:", target.Label())})
		}), 3),
	)
	return methods, close
}

// identityPublicKey returns the public key of a key file without its
// passphrase, or nil.
func identityPublicKey(path string) ssh.PublicKey {
	if data, err := os.ReadFile(path + ".pub"); err == nil {
		if pub, _, _, _, err := ssh.ParseAuthorizedKey(data); err == nil {
			return pub
		}
	}
	data, err := os.ReadFile(path)
	if err != nil {
		return nil
	}
	signer, err := ssh.ParsePrivateKey(data)
	if err == nil {
		return signer.PublicKey()
	}
	var missing *ssh.PassphraseMissingError
	if errors.As(err, &missing) {
		return missing.PublicKey
	}
	return nil
}

// identitySigner loads a key file. A key with a passphrase is only unlocked
// (asking the user) when the server accepts it.
func identitySigner(ctx context.Context, target Target, path string, prompt Prompter) ssh.Signer {
	data, err := os.ReadFile(path)
	if err != nil {
		return nil
	}
	signer, err := ssh.ParsePrivateKey(data)
	if err == nil {
		return signer
	}
	var missing *ssh.PassphraseMissingError
	if !errors.As(err, &missing) {
		return nil
	}
	pub := missing.PublicKey
	if pub == nil {
		pub = identityPublicKey(path)
	}
	if pub == nil {
		return nil
	}
	return &lockedSigner{pub: pub, unlock: func() (ssh.Signer, error) {
		for attempt := 0; attempt < 3; attempt++ {
			passphrase, err := prompt(ctx, Prompt{Kind: PromptPassphrase, Host: target.Label(),
				Message: fmt.Sprintf("Passphrase for key %s:", path)})
			if err != nil {
				return nil, err
			}
			signer, err := ssh.ParsePrivateKeyWithPassphrase(data, []byte(passphrase))
			if err == nil {
				return signer, nil
			}
		}
		return nil, &Error{Code: CodeAuthFailed, Err: fmt.Errorf("wrong passphrase for %s", path)}
	}}
}

// lockedSigner asks for the key's passphrase the first time it signs.
type lockedSigner struct {
	pub    ssh.PublicKey
	unlock func() (ssh.Signer, error)

	once   sync.Once
	signer ssh.Signer
	err    error
}

var _ ssh.MultiAlgorithmSigner = (*lockedSigner)(nil)

func (s *lockedSigner) PublicKey() ssh.PublicKey { return s.pub }

func (s *lockedSigner) Algorithms() []string {
	if s.pub.Type() == ssh.KeyAlgoRSA {
		return []string{ssh.KeyAlgoRSASHA512, ssh.KeyAlgoRSASHA256, ssh.KeyAlgoRSA}
	}
	return []string{s.pub.Type()}
}

func (s *lockedSigner) load() (ssh.AlgorithmSigner, error) {
	s.once.Do(func() { s.signer, s.err = s.unlock() })
	if s.err != nil {
		return nil, s.err
	}
	algoSigner, ok := s.signer.(ssh.AlgorithmSigner)
	if !ok {
		return nil, errors.New("key cannot choose a signature algorithm")
	}
	return algoSigner, nil
}

func (s *lockedSigner) Sign(rand io.Reader, data []byte) (*ssh.Signature, error) {
	signer, err := s.load()
	if err != nil {
		return nil, err
	}
	return signer.Sign(rand, data)
}

func (s *lockedSigner) SignWithAlgorithm(rand io.Reader, data []byte, algorithm string) (*ssh.Signature, error) {
	signer, err := s.load()
	if err != nil {
		return nil, err
	}
	return signer.SignWithAlgorithm(rand, data, algorithm)
}

// dialAgent connects to the SSH agent, or returns nil.
func dialAgent(identityAgent string) net.Conn {
	if identityAgent == "none" {
		return nil
	}
	address := identityAgent
	if address == "" {
		address = os.Getenv("SSH_AUTH_SOCK")
	}
	conn, err := dialAgentAddress(address)
	if err != nil {
		return nil
	}
	return conn
}
