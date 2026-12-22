// SPDX-License-Identifier: MPL-2.0

package remote

import (
	"context"
	"errors"
)

// Error codes sent to the UI. Folder errors use the codes of localfs.
const (
	CodeConnectFailed   = "connect_failed"
	CodeAuthFailed      = "auth_failed"
	CodeHostKeyChanged  = "host_key_changed"
	CodeHostKeyUnknown  = "host_key_unknown"
	CodeHostKeyRejected = "host_key_rejected"
	CodeHostKeyRevoked  = "host_key_revoked"
	CodeCancelled       = "cancelled"
	CodeConnectionLost  = "connection_lost"
)

// Error is a failure with a stable code for the UI.
type Error struct {
	Code string
	Err  error
}

func (e *Error) Error() string { return e.Code + ": " + e.Err.Error() }
func (e *Error) Unwrap() error { return e.Err }

// ErrCancelled is returned by a Prompter when the user cancels.
var ErrCancelled = &Error{Code: CodeCancelled, Err: errors.New("cancelled by the user")}

// PromptKind says what the user is asked for.
type PromptKind int

const (
	PromptPassword PromptKind = iota + 1
	PromptPassphrase
	PromptKeyboardInteractive
	// PromptHostKey asks to trust a new host key: answer "yes" to accept.
	PromptHostKey
	// PromptForwardAgent asks whether to forward the local SSH agent to a
	// server whose ForwardAgent is not set in the config: answer "yes".
	PromptForwardAgent
	// PromptHostKeyChanged asks to replace the known keys of a server whose
	// key has changed: answer "yes" to remove the old keys from known_hosts
	// and trust the new one.
	PromptHostKeyChanged
)

// Prompt is a question for the user.
type Prompt struct {
	Kind PromptKind
	// Host is user@host of the server that asks.
	Host    string
	Message string
	// Echo is true if the answer may be shown while typed.
	Echo        bool
	KeyType     string
	Fingerprint string
}

// Prompter asks the user and waits for the answer. It returns ErrCancelled
// if the user cancels, or the context's error.
type Prompter func(ctx context.Context, p Prompt) (string, error)
