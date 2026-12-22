// SPDX-License-Identifier: MPL-2.0

package textfile

import (
	"bytes"
	"context"
	"crypto/rand"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"path/filepath"
	"strings"
	"time"

	"golang.org/x/text/encoding"
	"golang.org/x/text/transform"

	"github.com/DirHatch/dirhatch/core/internal/localfs"
	"github.com/DirHatch/dirhatch/core/internal/vfs"
)

// SaveOptions control Save.
type SaveOptions struct {
	// Encoding is a WHATWG label. Empty: UTF-8.
	Encoding string
	BOM      bool
	// Size is the number of UTF-8 bytes that Next returns in total.
	Size int64
	// The file as it was read or last saved. Without Overwrite, a file with
	// another size, time, or ID (when ExpectFileID is set), a missing file,
	// or a link fails with CodeChanged.
	ExpectSize    int64
	ExpectModTime time.Time
	ExpectFileID  string
	Overwrite     bool
	// Guard, if set (root panels), refuses a folder that other users can
	// change with CodeUnsafeFolder, unless AllowUnsafe is set.
	Guard       *vfs.Guard
	AllowUnsafe bool
	// Create makes a new file at path, with mode 0644 (less with the
	// umask). Something already there, also a link, fails with CodeExists.
	// The Expect fields and Overwrite are not used.
	Create bool
	// Next returns the next part of the text.
	Next func(ctx context.Context) ([]byte, error)
}

// Save writes text to the file at path. A link at path is not followed
// (path is the file Read reported): it counts as a change, and Overwrite
// replaces it with the file.
//
// Like Vim's backupcopy=auto, Save writes a temporary file in the same
// folder and renames it over the file, so a failed save keeps the old
// file. It writes the file in place instead (a failed save may then leave
// it half-written) when it cannot create files in the folder, or when a
// new file would get another owner or group, or would break hard links.
func Save(ctx context.Context, fsys vfs.FS, path string, opts SaveOptions) (fs.FileInfo, error) {
	label := opts.Encoding
	if label == "" {
		label = UTF8
	}
	enc, name, err := lookup(label)
	if err != nil {
		return nil, err
	}

	if opts.Guard != nil && !opts.AllowUnsafe {
		if err := opts.Guard.Check(fsys.Dir(path)); err != nil {
			return nil, &Error{Code: CodeUnsafeFolder, Err: err}
		}
	}
	if opts.Create {
		return create(ctx, fsys, path, enc, name, opts)
	}
	stat, err := fsys.Lstat(path)
	exists := err == nil
	if err != nil && !errors.Is(err, fs.ErrNotExist) {
		return nil, classify(err)
	}
	if exists && stat.IsDir() {
		return nil, &Error{Code: CodeIsDirectory, Err: fmt.Errorf("%s is a folder", path)}
	}
	link := exists && stat.Mode()&fs.ModeSymlink != 0
	if !opts.Overwrite {
		switch {
		case !exists:
			return nil, &Error{Code: CodeChanged, Err: fmt.Errorf("%s was deleted", path)}
		case link:
			return nil, &Error{Code: CodeChanged, Err: fmt.Errorf("%s is a link now", path)}
		case stat.Size() != opts.ExpectSize || stat.ModTime().UnixMilli() != opts.ExpectModTime.UnixMilli(),
			opts.ExpectFileID != "" && vfs.FileID(stat) != opts.ExpectFileID:
			return nil, &Error{Code: CodeChanged, Err: fmt.Errorf("%s was changed", path)}
		}
	}
	perm := fs.FileMode(0o644)
	if link {
		// Never written through: replaced by the new file.
		stat = nil
	} else if exists {
		perm = stat.Mode().Perm()
	}

	w, tmp, err := openForSave(fsys, path, stat, perm)
	if err != nil {
		return nil, err
	}
	if tmp == "" {
		err = saveInPlace(ctx, fsys, path, stat, enc, name, opts)
	} else {
		err = writeText(ctx, w, enc, name, opts)
		// Create is subject to the umask. Through the open file: another
		// user who can change the folder could have put a link in its place.
		modeSet := false
		if f, ok := w.(interface{ Chmod(fs.FileMode) error }); ok && err == nil {
			modeSet = f.Chmod(perm) == nil
		}
		if closeErr := w.Close(); err == nil && closeErr != nil {
			err = classify(closeErr)
		}
		if err == nil {
			if !modeSet {
				err = fsys.Chmod(tmp, perm)
			}
			if err == nil {
				err = fsys.Rename(tmp, path)
			}
			if err != nil {
				err = classify(err)
			}
		}
		if err != nil {
			fsys.Remove(tmp)
		}
	}
	if err != nil {
		return nil, err
	}
	info, err := fsys.Lstat(path)
	if err != nil {
		return nil, classify(err)
	}
	return info, nil
}

// create writes a new file at path. fsys.Create fails if path exists, so it
// never replaces a file or follows a link put there meanwhile.
func create(ctx context.Context, fsys vfs.FS, path string, enc encoding.Encoding, name string,
	opts SaveOptions) (fs.FileInfo, error) {
	// SFTP servers may not say why an exclusive create failed.
	createError := func(err error) error {
		if _, statErr := fsys.Lstat(path); statErr == nil {
			return &Error{Code: CodeExists, Err: fmt.Errorf("%s already exists", path)}
		}
		return classify(err)
	}
	w, err := fsys.Create(path, 0o644)
	if err != nil {
		return nil, createError(err)
	}
	err = writeText(ctx, w, enc, name, opts)
	if closeErr := w.Close(); closeErr != nil {
		// Path may be another file now (a server file can be moved there
		// when it is closed): keep it.
		if err == nil {
			err = createError(closeErr)
		}
		return nil, err
	}
	if err != nil {
		_ = fsys.Remove(path)
		return nil, err
	}
	info, err := fsys.Lstat(path)
	if err != nil {
		return nil, classify(err)
	}
	return info, nil
}

// resolveLinks follows symbolic links at the end of p. A missing p is
// returned as it is.
func resolveLinks(fsys vfs.FS, p string) (string, error) {
	for range 40 {
		info, err := fsys.Lstat(p)
		if errors.Is(err, fs.ErrNotExist) {
			return p, nil
		}
		if err != nil {
			return "", classify(err)
		}
		if info.Mode()&fs.ModeSymlink == 0 {
			return p, nil
		}
		target, err := fsys.Readlink(p)
		if err != nil {
			return "", classify(err)
		}
		// Server paths always start with "/"; filepath knows local ones.
		if !strings.HasPrefix(target, "/") && !filepath.IsAbs(target) {
			target = fsys.Join(fsys.Dir(p), target)
		}
		p = target
	}
	return "", &Error{Code: localfs.CodeIO, Err: fmt.Errorf("too many symbolic links at %s", p)}
}

// saveInPlace gets and converts all of the text first, so a failure (an
// unsupported character, cancelling, a lost connection) cannot leave the
// file empty; only a failure while writing it can. stat is target as
// checked: the file that is opened must still be it.
func saveInPlace(ctx context.Context, fsys vfs.FS, target string, stat fs.FileInfo, enc encoding.Encoding,
	name string, opts SaveOptions) error {
	var data bytes.Buffer
	if err := writeText(ctx, &data, enc, name, opts); err != nil {
		return err
	}
	if err := ctx.Err(); err != nil {
		return classify(err)
	}
	w, err := fsys.OpenWrite(target)
	if err != nil {
		return classify(err)
	}
	f, ok := w.(interface {
		Stat() (fs.FileInfo, error)
		Truncate(size int64) error
	})
	if !ok {
		_ = w.Close()
		return &Error{Code: localfs.CodeIO, Err: fmt.Errorf("%s cannot be written in place", target)}
	}
	// A server may follow a link put there meanwhile: check before the file
	// is emptied.
	if info, err := f.Stat(); err != nil || vfs.FileID(info) != vfs.FileID(stat) ||
		info.Size() != stat.Size() || !info.ModTime().Equal(stat.ModTime()) {
		_ = w.Close()
		return &Error{Code: CodeChanged, Err: fmt.Errorf("%s was changed", target)}
	}
	err = f.Truncate(0)
	if err == nil {
		// io.Copy uses the SFTP writer's ReadFrom (many requests in flight).
		_, err = io.Copy(w, &data)
	}
	if closeErr := w.Close(); err == nil {
		err = closeErr
	}
	if err != nil {
		return classify(err)
	}
	return nil
}

// openForSave opens a temporary file next to target. It returns no writer
// and tmp "" if target must be written in place. stat is nil if target
// does not exist.
func openForSave(fsys vfs.FS, target string, stat fs.FileInfo, perm fs.FileMode) (io.WriteCloser, string, error) {
	inPlace := func() (io.WriteCloser, string, error) { return nil, "", nil }
	if stat != nil {
		if links, ok := vfs.Links(fsys, target, stat); ok && links > 1 {
			return inPlace()
		}
	}

	suffix := make([]byte, 4)
	rand.Read(suffix)
	tmp := fsys.Join(fsys.Dir(target), "."+fsys.Base(target)+".dirhatch-"+hex.EncodeToString(suffix))
	w, err := fsys.Create(tmp, perm)
	if err != nil {
		if stat != nil && errors.Is(err, fs.ErrPermission) {
			return inPlace()
		}
		return nil, "", classify(err)
	}
	if stat != nil && !sameOwner(fsys, tmp, stat) {
		w.Close()
		fsys.Remove(tmp)
		return inPlace()
	}
	return w, tmp, nil
}

// sameOwner reports whether the new file tmp has the owner and group of
// the existing file. Unknown owners count as the same.
func sameOwner(fsys vfs.FS, tmp string, stat fs.FileInfo) bool {
	uid, gid, ok := vfs.Owner(stat)
	if !ok {
		return true
	}
	info, err := fsys.Stat(tmp)
	if err != nil {
		return true
	}
	tmpUID, tmpGID, ok := vfs.Owner(info)
	return !ok || (uid == tmpUID && gid == tmpGID)
}

func writeText(ctx context.Context, w io.Writer, enc encoding.Encoding, name string, opts SaveOptions) error {
	if opts.BOM {
		if bom := boms[name]; bom != nil {
			if _, err := w.Write(bom); err != nil {
				return classify(err)
			}
		}
	}
	out := w
	var encoder *transform.Writer
	if enc != nil {
		encoder = transform.NewWriter(w, enc.NewEncoder())
		out = encoder
	}
	writeErr := func(err error) error {
		if isUnsupported(err) {
			return &Error{Code: CodeUnsupportedChar,
				Err: fmt.Errorf("the text has characters that %s cannot store", name)}
		}
		return classify(err)
	}

	var sent int64
	for sent < opts.Size {
		if err := ctx.Err(); err != nil {
			return classify(err)
		}
		data, err := opts.Next(ctx)
		if err != nil {
			return classify(err)
		}
		if len(data) == 0 || sent+int64(len(data)) > opts.Size {
			return &Error{Code: localfs.CodeIO, Err: fmt.Errorf("got %d bytes of text after %d, want %d in total",
				len(data), sent, opts.Size)}
		}
		sent += int64(len(data))
		if _, err := out.Write(data); err != nil {
			return writeErr(err)
		}
	}
	if encoder != nil {
		if err := encoder.Close(); err != nil {
			return writeErr(err)
		}
	}
	return nil
}
