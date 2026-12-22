// SPDX-License-Identifier: MPL-2.0

// Package textfile reads and saves files for the built-in viewer and
// editor (ADR-0015). The UI always gets and sends UTF-8; this package
// converts from and to the file's encoding.
package textfile

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"io/fs"
	"strings"
	"unicode/utf8"

	"golang.org/x/text/encoding"
	"golang.org/x/text/encoding/htmlindex"

	"github.com/DirHatch/dirhatch/core/internal/localfs"
)

// Error codes sent to the UI, besides the codes of localfs.
const (
	CodeIsDirectory     = "is_a_directory"
	CodeTooBig          = "too_big"
	CodeBinary          = "binary"
	CodeUnknownEncoding = "unknown_encoding"
	CodeChanged         = "changed"
	CodeUnsupportedChar = "unsupported_character"
	CodeUnsafeFolder    = "unsafe_folder"
	CodeExists          = "exists"
)

// Error is a failure with a stable code for the UI.
type Error struct {
	Code string
	Err  error
}

func (e *Error) Error() string { return e.Code + ": " + e.Err.Error() }
func (e *Error) Unwrap() error { return e.Err }

// UTF8 is the name of the encoding whose bytes pass through unchanged.
const UTF8 = "utf-8"

// fallback is used for text that is not valid UTF-8 and has no BOM.
const fallback = "windows-1252"

// sniffSize is how much of the start of a file is checked for a BOM, NUL
// bytes, and valid UTF-8.
const sniffSize = 64 << 10

var boms = map[string][]byte{
	"utf-8":    {0xEF, 0xBB, 0xBF},
	"utf-16le": {0xFF, 0xFE},
	"utf-16be": {0xFE, 0xFF},
}

// lookup returns the encoding for a WHATWG label and its canonical name.
// A nil encoding means UTF-8: the bytes pass through unchanged, so
// invalid sequences survive a save.
func lookup(label string) (encoding.Encoding, string, error) {
	enc, err := htmlindex.Get(strings.TrimSpace(label))
	if err != nil {
		return nil, "", &Error{Code: CodeUnknownEncoding, Err: fmt.Errorf("unknown encoding %q", label)}
	}
	name, err := htmlindex.Name(enc)
	if err != nil {
		return nil, "", &Error{Code: CodeUnknownEncoding, Err: fmt.Errorf("unknown encoding %q", label)}
	}
	if name == UTF8 {
		return nil, UTF8, nil
	}
	return enc, name, nil
}

// detected is what the start of a file says about it.
type detected struct {
	encoding string
	bom      bool
	binary   bool
}

// detect looks at the start of a file. complete is true if head is the
// whole file. A file with a UTF-16 BOM is not binary even though it has
// NUL bytes.
func detect(head []byte, complete bool) detected {
	for _, name := range []string{"utf-8", "utf-16le", "utf-16be"} {
		if bytes.HasPrefix(head, boms[name]) {
			return detected{encoding: name, bom: true}
		}
	}
	if bytes.IndexByte(head, 0) >= 0 {
		return detected{encoding: UTF8, binary: true}
	}
	if validUTF8(head, complete) {
		return detected{encoding: UTF8}
	}
	return detected{encoding: fallback}
}

// validUTF8 is utf8.Valid, but a sequence cut off at the end of an
// incomplete head is allowed.
func validUTF8(head []byte, complete bool) bool {
	if !complete {
		for i := len(head) - 1; i >= 0 && i >= len(head)-utf8.UTFMax; i-- {
			if utf8.RuneStart(head[i]) {
				if !utf8.FullRune(head[i:]) {
					head = head[:i]
				}
				break
			}
		}
	}
	return utf8.Valid(head)
}

// classify gives a file system error a code for the UI.
func classify(err error) error {
	var te *Error
	var le *localfs.Error
	switch {
	case errors.As(err, &te), errors.As(err, &le):
		return err
	case errors.Is(err, context.Canceled):
		return &localfs.Error{Code: localfs.CodeCancelled, Err: err}
	case errors.Is(err, fs.ErrNotExist):
		return &localfs.Error{Code: localfs.CodeNotFound, Err: err}
	case errors.Is(err, fs.ErrPermission):
		return &localfs.Error{Code: localfs.CodePermissionDenied, Err: err}
	default:
		return &localfs.Error{Code: localfs.CodeIO, Err: err}
	}
}

// isUnsupported reports whether an encoder failed because the text has a
// character that the encoding cannot store.
func isUnsupported(err error) bool {
	var repertoire interface{ Replacement() byte }
	return errors.As(err, &repertoire) || errors.Is(err, encoding.ErrInvalidUTF8)
}
