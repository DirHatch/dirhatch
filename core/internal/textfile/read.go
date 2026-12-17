// SPDX-License-Identifier: MPL-2.0

package textfile

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"time"

	"golang.org/x/text/transform"

	"github.com/DirHatch/dirhatch/core/internal/vfs"
)

// Info describes a file being read.
type Info struct {
	// Path is the file that is read: the path with links followed.
	Path     string
	Size     int64
	ModTime  time.Time
	Encoding string
	BOM      bool
	Binary   bool
	// FileID identifies the file (vfs.FileID), for SaveOptions.ExpectFileID.
	FileID string
}

// ReadOptions control Read.
type ReadOptions struct {
	// Encoding is a WHATWG label. Empty: detect it.
	Encoding string
	// MaxSize fails with CodeTooBig for bigger files. 0: no limit.
	MaxSize int64
	// AllowBinary reads a file with NUL bytes at the start instead of
	// failing with CodeBinary.
	AllowBinary bool
	// PageSize is the most UTF-8 bytes per page. 0: 1 MiB.
	PageSize int
}

// Read reads the file at path (links are followed: Info.Path is the file)
// and sends its text as UTF-8: first started, then the pages in order. page
// must not keep data after it returns.
func Read(ctx context.Context, fsys vfs.FS, path string, opts ReadOptions,
	started func(Info) error, page func(data []byte) error) error {
	var explicit *detected
	if opts.Encoding != "" {
		_, name, err := lookup(opts.Encoding)
		if err != nil {
			return err
		}
		explicit = &detected{encoding: name}
	}

	// Saving writes this very file, and does not follow links (Save).
	path, err := resolveLinks(fsys, path)
	if err != nil {
		return err
	}
	stat, err := fsys.Stat(path)
	if err != nil {
		return classify(err)
	}
	if stat.IsDir() {
		return &Error{Code: CodeIsDirectory, Err: fmt.Errorf("%s is a folder", path)}
	}
	if opts.MaxSize > 0 && stat.Size() > opts.MaxSize {
		return &Error{Code: CodeTooBig,
			Err: fmt.Errorf("%s has %d bytes, more than %d", path, stat.Size(), opts.MaxSize)}
	}

	file, err := fsys.Open(path)
	if err != nil {
		return classify(err)
	}
	defer file.Close()
	// The file that was opened, if path changed meanwhile.
	if f, ok := file.(interface{ Stat() (fs.FileInfo, error) }); ok {
		if info, err := f.Stat(); err == nil {
			stat = info
		}
	}

	head := make([]byte, sniffSize)
	n, err := io.ReadFull(file, head)
	complete := errors.Is(err, io.EOF) || errors.Is(err, io.ErrUnexpectedEOF)
	if err != nil && !complete {
		return classify(err)
	}
	head = head[:n]

	found := detect(head, complete)
	if explicit != nil {
		// The BOM of the chosen encoding is still not part of the text.
		explicit.binary = found.binary && !found.bom
		bom := boms[explicit.encoding]
		explicit.bom = bom != nil && bytes.HasPrefix(head, bom)
		found = *explicit
	} else if found.binary && !opts.AllowBinary {
		return &Error{Code: CodeBinary, Err: fmt.Errorf("%s looks like a binary file", path)}
	}
	if found.bom {
		head = head[len(boms[found.encoding]):]
	}

	if err := started(Info{
		Path: path, Size: stat.Size(), ModTime: stat.ModTime(),
		Encoding: found.encoding, BOM: found.bom, Binary: found.binary, FileID: vfs.FileID(stat),
	}); err != nil {
		return err
	}

	enc, _, _ := lookup(found.encoding)
	body := io.MultiReader(bytes.NewReader(head), file)
	if enc != nil {
		body = transform.NewReader(body, enc.NewDecoder())
	}
	pageSize := opts.PageSize
	if pageSize <= 0 {
		pageSize = 1 << 20
	}
	buf := make([]byte, pageSize)
	for {
		if err := ctx.Err(); err != nil {
			return classify(err)
		}
		n, err := io.ReadFull(body, buf)
		if n > 0 {
			if err := page(buf[:n]); err != nil {
				return err
			}
		}
		if errors.Is(err, io.EOF) || errors.Is(err, io.ErrUnexpectedEOF) {
			return nil
		}
		if err != nil {
			return classify(err)
		}
	}
}
