// SPDX-License-Identifier: MPL-2.0

// Package localfs reads folders on the local disk.
package localfs

import (
	"context"
	"errors"
	"io"
	"io/fs"
	"os"
	"path/filepath"
	"syscall"
)

// EntryType is the kind of a folder entry.
type EntryType int

const (
	TypeUnknown EntryType = iota
	TypeFile
	TypeDirectory
	TypeSymlink
	TypeOther
)

// Entry describes one item in a folder.
type Entry struct {
	Name string
	Type EntryType
	// TargetType is the type a symlink points to, or TypeUnknown if the
	// target is missing. Unused for other types.
	TargetType  EntryType
	Size        int64
	ModUnixMs   int64
	Permissions uint32
}

// Error codes returned in *Error.
const (
	CodeNotFound         = "not_found"
	CodePermissionDenied = "permission_denied"
	CodeNotADirectory    = "not_a_directory"
	CodeCancelled        = "cancelled"
	CodeIO               = "io_error"
)

// Error is a listing failure with a stable code for the UI.
type Error struct {
	Code string
	Err  error
}

func (e *Error) Error() string { return e.Code + ": " + e.Err.Error() }
func (e *Error) Unwrap() error { return e.Err }

// ListOptions controls how entries are delivered.
type ListOptions struct {
	// FirstPageSize is the size of the first page, kept small so the UI can
	// show rows quickly.
	FirstPageSize int
	// PageSize is the size of every later page.
	PageSize int
}

// DefaultListOptions are used by the core.
var DefaultListOptions = ListOptions{FirstPageSize: 200, PageSize: 2000}

// Resolve returns the absolute, cleaned folder for path joined with child.
// An empty path means the user's home folder.
func Resolve(path, child string) (string, error) {
	if path == "" {
		home, err := os.UserHomeDir()
		if err != nil {
			return "", &Error{Code: CodeNotFound, Err: err}
		}
		path = home
	}
	return filepath.Abs(filepath.Join(path, child))
}

// HasParent reports whether dir (absolute and clean) is below a root folder.
func HasParent(dir string) bool {
	return filepath.Dir(dir) != dir
}

// List reads dir and calls started once the folder is open, then page for
// every batch of entries. It stops with a CodeCancelled error when ctx is
// cancelled, and returns the number of entries delivered.
func List(ctx context.Context, dir string, opts ListOptions,
	started func() error, page func([]Entry) error) (int, error) {
	f, err := os.Open(dir)
	if err != nil {
		return 0, classify(err)
	}
	defer f.Close()

	info, err := f.Stat()
	if err != nil {
		return 0, classify(err)
	}
	if !info.IsDir() {
		return 0, &Error{Code: CodeNotADirectory, Err: errors.New(dir + " is not a folder")}
	}
	if err := started(); err != nil {
		return 0, err
	}

	total := 0
	size := opts.FirstPageSize
	for {
		if err := ctx.Err(); err != nil {
			return total, &Error{Code: CodeCancelled, Err: err}
		}
		dirEntries, readErr := f.ReadDir(size)
		entries := make([]Entry, 0, len(dirEntries))
		for _, de := range dirEntries {
			if e, ok := makeEntry(dir, de); ok {
				entries = append(entries, e)
			}
		}
		if len(entries) > 0 {
			if err := page(entries); err != nil {
				return total, err
			}
			total += len(entries)
		}
		if errors.Is(readErr, io.EOF) {
			return total, nil
		}
		if readErr != nil {
			return total, classify(readErr)
		}
		size = opts.PageSize
	}
}

// makeEntry returns false for entries that disappeared while reading.
func makeEntry(dir string, de fs.DirEntry) (Entry, bool) {
	info, err := de.Info()
	if err != nil {
		return Entry{}, false
	}
	e := Entry{
		Name:        de.Name(),
		Type:        typeOf(info.Mode()),
		Size:        info.Size(),
		ModUnixMs:   info.ModTime().UnixMilli(),
		Permissions: uint32(info.Mode().Perm()),
	}
	if e.Type == TypeDirectory {
		e.Size = 0
	}
	if e.Type == TypeSymlink {
		if target, err := os.Stat(filepath.Join(dir, de.Name())); err == nil {
			e.TargetType = typeOf(target.Mode())
		}
	}
	return e, true
}

func typeOf(mode fs.FileMode) EntryType {
	switch {
	case mode.IsRegular():
		return TypeFile
	case mode.IsDir():
		return TypeDirectory
	case mode&fs.ModeSymlink != 0:
		return TypeSymlink
	default:
		return TypeOther
	}
}

func classify(err error) error {
	switch {
	case errors.Is(err, fs.ErrNotExist):
		return &Error{Code: CodeNotFound, Err: err}
	case errors.Is(err, fs.ErrPermission):
		return &Error{Code: CodePermissionDenied, Err: err}
	case errors.Is(err, syscall.ENOTDIR):
		return &Error{Code: CodeNotADirectory, Err: err}
	default:
		return &Error{Code: CodeIO, Err: err}
	}
}
