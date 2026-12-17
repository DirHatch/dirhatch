// SPDX-License-Identifier: MPL-2.0

package transfer

import (
	"errors"
	"fmt"
	"io/fs"

	"context"

	"github.com/DirHatch/dirhatch/core/internal/vfs"
)

// Error codes of MakeDir.
const (
	CodeExists      = "exists"
	CodeInvalidName = "invalid_name"
)

// Remove deletes Names in SrcDir from Src, folders with everything in them,
// for good. Links are removed, never followed. Failed entries are asked
// about like when copying; a folder stays if anything in it does.
// Result.Files counts the removed entries, folders included.
func Remove(ctx context.Context, opts Options) (Result, error) {
	j := &job{Options: opts, ctx: ctx}
	if j.Pause == nil {
		j.Pause = &Gate{}
	}
	err := j.remove()
	j.progress.Current = ""
	j.report(true)
	if err != nil && (errors.Is(err, ErrCancelled) || ctx.Err() != nil) {
		return j.result, &Error{Code: CodeCancelled, Err: errors.New("cancelled")}
	}
	var fatal *Error
	if err != nil && !errors.As(err, &fatal) {
		err = &Error{Code: CodeFailed, Err: err}
	}
	return j.result, err
}

func (j *job) remove() error {
	for _, name := range j.Names {
		if err := j.Src.CheckName(name); err != nil {
			return &Error{Code: CodeInvalidName, Err: err}
		}
	}
	if ok, err := j.safe(j.SrcGuard, j.SrcDir); err != nil {
		return err
	} else if !ok {
		j.result.Errors += int64(len(j.Names))
		return nil
	}
	j.progress.Scanning = true
	j.report(true)
	for _, name := range j.Names {
		if err := j.countAll(j.Src.Join(j.SrcDir, name)); err != nil {
			return err
		}
	}
	j.progress.Scanning = false
	j.report(true)
	for _, name := range j.Names {
		if _, err := j.removeEntry(j.Src.Join(j.SrcDir, name)); err != nil {
			return err
		}
	}
	return nil
}

// countAll counts an entry and everything below it.
func (j *job) countAll(p string) error {
	if err := j.ctx.Err(); err != nil {
		return err
	}
	info, err := j.Src.Lstat(p)
	if err != nil {
		return nil // reported when removing
	}
	j.progress.FilesTotal++
	j.report(false)
	if !info.IsDir() {
		return nil
	}
	entries, err := j.Src.ReadDir(p)
	if err != nil {
		return nil
	}
	for _, e := range entries {
		if j.Src.CheckName(e.Name()) != nil {
			continue // reported when removing
		}
		if err := j.countAll(j.Src.Join(p, e.Name())); err != nil {
			return err
		}
	}
	return nil
}

// countTree returns how many entries p and everything below it are.
func (j *job) countTree(p string) int64 {
	info, err := j.Src.Lstat(p)
	if err != nil {
		return 0
	}
	n := int64(1)
	if info.IsDir() {
		entries, _ := j.Src.ReadDir(p)
		for _, e := range entries {
			if j.Src.CheckName(e.Name()) == nil {
				n += j.countTree(j.Src.Join(p, e.Name()))
			}
		}
	}
	return n
}

// removeEntry removes p and, for a folder, everything in it. done is false
// if something stayed.
func (j *job) removeEntry(p string) (done bool, err error) {
	if err := j.Pause.Wait(j.ctx); err != nil {
		return false, err
	}
	var info fs.FileInfo
	if err := j.retry(p, "", func() (err error) { info, err = j.Src.Lstat(p); return }); err != nil {
		return false, j.skipped(err, 1, 0)
	}
	j.progress.Current = p
	if info.IsDir() {
		if ok, err := j.safe(j.SrcGuard, p); err != nil {
			return false, err
		} else if !ok {
			return false, j.skipped(errSkipped, j.countTree(p), 0)
		}
		var entries []fs.FileInfo
		if err := j.retry(p, "", func() (err error) { entries, err = j.Src.ReadDir(p); return }); err != nil {
			return false, j.skipped(err, 1, 0)
		}
		all := true
		for _, e := range entries {
			if err := j.Src.CheckName(e.Name()); err != nil {
				if err := j.refuse(p, "", err, 0, 0); err != nil {
					return false, err
				}
				all = false
				continue
			}
			done, err := j.removeEntry(j.Src.Join(p, e.Name()))
			if err != nil {
				return false, err
			}
			all = all && done
		}
		if !all {
			// Counted as done: it stays because of what is in it.
			j.progress.FilesDone++
			return false, nil
		}
	}
	if err := j.retry(p, "", func() error { return j.Src.Remove(p) }); err != nil {
		return false, j.skipped(err, 1, 0)
	}
	j.result.Files++
	j.progress.FilesDone++
	j.report(false)
	return true, nil
}

// MakeDir creates the folder p and any missing parents. It fails with
// CodeExists if p exists.
func MakeDir(f vfs.FS, p string) error {
	if _, err := f.Lstat(p); err == nil {
		return &Error{Code: CodeExists, Err: fmt.Errorf("%s already exists", p)}
	}
	var missing []string
	for dir := p; ; {
		if _, err := f.Stat(dir); err == nil {
			break
		} else if !errors.Is(err, fs.ErrNotExist) {
			return &Error{Code: CodeFailed, Err: err}
		}
		missing = append(missing, dir)
		parent := f.Dir(dir)
		if parent == dir {
			break
		}
		dir = parent
	}
	for i := len(missing) - 1; i >= 0; i-- {
		if err := f.Mkdir(missing[i], 0o755); err != nil {
			return &Error{Code: CodeFailed, Err: fmt.Errorf("creating %s: %w", missing[i], err)}
		}
	}
	return nil
}
