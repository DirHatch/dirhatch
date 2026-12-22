// SPDX-License-Identifier: MPL-2.0

package textfile

import (
	"bytes"
	"context"
	"errors"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"

	"github.com/DirHatch/dirhatch/core/internal/localfs"
	"github.com/DirHatch/dirhatch/core/internal/vfs"
)

func code(err error) string {
	var te *Error
	var le *localfs.Error
	switch {
	case errors.As(err, &te):
		return te.Code
	case errors.As(err, &le):
		return le.Code
	case err == nil:
		return ""
	default:
		return "uncoded: " + err.Error()
	}
}

func readAll(t *testing.T, path string, opts ReadOptions) (Info, []byte, error) {
	t.Helper()
	var info Info
	var text bytes.Buffer
	err := Read(context.Background(), vfs.Local{}, path, opts,
		func(i Info) error { info = i; return nil },
		func(data []byte) error { text.Write(data); return nil })
	return info, text.Bytes(), err
}

func TestReadDetectsEncoding(t *testing.T) {
	dir := t.TempDir()
	// "é" crosses the end of the part that is checked for UTF-8.
	long := strings.Repeat("a", sniffSize-1) + "é"
	tests := []struct {
		name     string
		data     []byte
		opts     ReadOptions
		want     string
		encoding string
		bom      bool
		binary   bool
	}{
		{"utf8", []byte("Привіт\n"), ReadOptions{}, "Привіт\n", "utf-8", false, false},
		{"utf8-bom", []byte("\xEF\xBB\xBFhi"), ReadOptions{}, "hi", "utf-8", true, false},
		{"utf16le-bom", []byte("\xFF\xFEh\x00\x56\x04"), ReadOptions{}, "hі", "utf-16le", true, false},
		{"fallback", []byte("caf\xE9"), ReadOptions{}, "café", "windows-1252", false, false},
		{"explicit", []byte("\xCF\xF0\xE8\xE2\xB3\xF2"), ReadOptions{Encoding: "cp1251"}, "Привіт", "windows-1251", false, false},
		{"long-utf8", []byte(long), ReadOptions{PageSize: 1000}, long, "utf-8", false, false},
		{"binary", []byte("a\x00\xFFb"), ReadOptions{AllowBinary: true}, "a\x00\xFFb", "utf-8", false, true},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			path := filepath.Join(dir, tt.name)
			os.WriteFile(path, tt.data, 0o644)
			info, text, err := readAll(t, path, tt.opts)
			if err != nil {
				t.Fatal(err)
			}
			if string(text) != tt.want || info.Encoding != tt.encoding || info.BOM != tt.bom ||
				info.Binary != tt.binary || info.Size != int64(len(tt.data)) {
				t.Fatalf("got %q %+v", text, info)
			}
		})
	}
}

func TestReadErrors(t *testing.T) {
	dir := t.TempDir()
	os.WriteFile(filepath.Join(dir, "big"), make([]byte, 100), 0o644)
	os.WriteFile(filepath.Join(dir, "bin"), []byte("\x7fELF\x00\x01"), 0o644)
	tests := []struct {
		name string
		path string
		opts ReadOptions
		want string
	}{
		{"too big", "big", ReadOptions{MaxSize: 99}, CodeTooBig},
		{"binary", "bin", ReadOptions{}, CodeBinary},
		{"folder", ".", ReadOptions{}, CodeIsDirectory},
		{"missing", "nope", ReadOptions{}, localfs.CodeNotFound},
		{"encoding", "bin", ReadOptions{Encoding: "klingon"}, CodeUnknownEncoding},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			if _, _, err := readAll(t, filepath.Join(dir, tt.path), tt.opts); code(err) != tt.want {
				t.Fatalf("error %v, want %s", err, tt.want)
			}
		})
	}
}

// save saves text to path, sending it in parts of 3 bytes.
func save(path, text string, opts SaveOptions) (os.FileInfo, error) {
	opts.Size = int64(len(text))
	opts.Next = func(context.Context) ([]byte, error) {
		part := text[:min(3, len(text))]
		text = text[len(part):]
		return []byte(part), nil
	}
	return Save(context.Background(), vfs.Local{}, path, opts)
}

func expect(t *testing.T, path string) SaveOptions {
	t.Helper()
	info, err := os.Stat(path)
	if err != nil {
		t.Fatal(err)
	}
	return SaveOptions{ExpectSize: info.Size(), ExpectModTime: info.ModTime()}
}

func TestSaveConvertsAndKeepsMode(t *testing.T) {
	dir := t.TempDir()
	path := filepath.Join(dir, "f.txt")
	os.WriteFile(path, []byte("old"), 0o640)

	opts := expect(t, path)
	opts.Encoding, opts.BOM = "utf-16le", true
	info, err := save(path, "Привіт", opts)
	if err != nil {
		t.Fatal(err)
	}
	got, _ := os.ReadFile(path)
	if want := "\xFF\xFE\x1f\x04@\x048\x042\x04V\x04B\x04"; string(got) != want {
		t.Fatalf("file %q, want %q", got, want)
	}
	// Windows has no Unix modes.
	if (runtime.GOOS != "windows" && info.Mode().Perm() != 0o640) || info.Size() != int64(len(got)) {
		t.Fatalf("info %v %d", info.Mode(), info.Size())
	}
	if entries, _ := os.ReadDir(dir); len(entries) != 1 {
		t.Fatalf("left files behind: %v", entries)
	}
}

func TestSaveRefusesChangedFile(t *testing.T) {
	dir := t.TempDir()
	path := filepath.Join(dir, "f.txt")
	os.WriteFile(path, []byte("old"), 0o644)
	opts := expect(t, path)
	os.WriteFile(path, []byte("other"), 0o644)

	if _, err := save(path, "new", opts); code(err) != CodeChanged {
		t.Fatalf("changed file: %v", err)
	}
	opts.Overwrite = true
	if _, err := save(path, "new", opts); err != nil {
		t.Fatal(err)
	}
	opts.Overwrite = false
	if got, _ := os.ReadFile(path); string(got) != "new" {
		t.Fatalf("file %q", got)
	}
	os.Remove(path)
	if _, err := save(path, "x", opts); code(err) != CodeChanged {
		t.Fatalf("deleted file: %v", err)
	}
}

func TestSaveCreatesOnlyNewFiles(t *testing.T) {
	dir := t.TempDir()
	path := filepath.Join(dir, "new.txt")
	opts := SaveOptions{Create: true, Encoding: "windows-1251"}

	// A failed create leaves no file.
	if _, err := save(path, "😀", opts); code(err) != CodeUnsupportedChar {
		t.Fatalf("error %v", err)
	}
	if entries, _ := os.ReadDir(dir); len(entries) != 0 {
		t.Fatalf("left files behind: %v", entries)
	}
	if _, err := save(path, "Привіт", opts); err != nil {
		t.Fatal(err)
	}
	if got, _ := os.ReadFile(path); string(got) != "\xcf\xf0\xe8\xe2\xb3\xf2" {
		t.Fatalf("file %q", got)
	}

	// Something is there now: it is kept.
	if _, err := save(path, "other", opts); code(err) != CodeExists {
		t.Fatalf("existing file: %v", err)
	}
	if runtime.GOOS != "windows" {
		link := filepath.Join(dir, "link.txt")
		os.Symlink(filepath.Join(dir, "missing.txt"), link)
		if _, err := save(link, "other", opts); code(err) != CodeExists {
			t.Fatalf("link: %v", err)
		}
		if _, err := os.Lstat(filepath.Join(dir, "missing.txt")); err == nil {
			t.Fatal("created the file the link leads to")
		}
	}
	if got, _ := os.ReadFile(path); string(got) != "\xcf\xf0\xe8\xe2\xb3\xf2" {
		t.Fatalf("file %q", got)
	}
}

func TestSaveKeepsOldFileOnUnsupportedCharacter(t *testing.T) {
	dir := t.TempDir()
	path := filepath.Join(dir, "f.txt")
	os.WriteFile(path, []byte("old"), 0o644)
	opts := expect(t, path)
	opts.Encoding = "windows-1251"

	if _, err := save(path, "Привіт 😀", opts); code(err) != CodeUnsupportedChar {
		t.Fatalf("error %v", err)
	}
	if got, _ := os.ReadFile(path); string(got) != "old" {
		t.Fatalf("file %q", got)
	}
	if entries, _ := os.ReadDir(dir); len(entries) != 1 {
		t.Fatalf("left files behind: %v", entries)
	}
}

// Read reports the file a link leads to; saving writes that file, never
// through the link, and in place when it has other hard links.
func TestSaveWritesTheFileReadAndKeepsHardLinks(t *testing.T) {
	dir := t.TempDir()
	target := filepath.Join(dir, "target")
	os.WriteFile(target, []byte("old"), 0o644)
	link := filepath.Join(dir, "link")
	if err := os.Symlink("target", link); err != nil {
		t.Skip("no symbolic links:", err)
	}
	hard := filepath.Join(dir, "hard")
	if err := os.Link(target, hard); err != nil {
		t.Skip("no hard links:", err)
	}

	info, _, err := readAll(t, link, ReadOptions{})
	if err != nil || info.Path != target {
		t.Fatalf("read %q, %v", info.Path, err)
	}
	if _, err := save(link, "new", expect(t, target)); code(err) != CodeChanged {
		t.Fatalf("saved through the link: %v", err)
	}
	opts := expect(t, target)
	opts.ExpectFileID = info.FileID
	if _, err := save(info.Path, "new", opts); err != nil {
		t.Fatal(err)
	}
	if info, _ := os.Lstat(link); info.Mode()&os.ModeSymlink == 0 {
		t.Fatal("the link was replaced")
	}
	// Written in place: the other hard link sees the new text.
	if got, _ := os.ReadFile(hard); string(got) != "new" {
		t.Fatalf("hard link %q", got)
	}
}

// Another user who can change the folder swaps the file for a link, or for
// another file, with the same size and time: saving must not write there.
func TestSaveRefusesASwappedFile(t *testing.T) {
	dir := t.TempDir()
	path := filepath.Join(dir, "notes.txt")
	secret := filepath.Join(dir, "secret")
	os.WriteFile(path, []byte("old"), 0o644)
	os.WriteFile(secret, []byte("abc"), 0o600)
	info, _, err := readAll(t, path, ReadOptions{})
	if err != nil {
		t.Fatal(err)
	}
	opts := expect(t, path)
	opts.ExpectFileID = info.FileID
	os.Chtimes(secret, opts.ExpectModTime, opts.ExpectModTime)
	os.Remove(path)
	if err := os.Symlink(secret, path); err != nil {
		t.Skip("no symbolic links:", err)
	}
	if _, err := save(path, "new", opts); code(err) != CodeChanged {
		t.Fatalf("link: %v", err)
	}
	// Overwriting replaces the link.
	opts.Overwrite = true
	if _, err := save(path, "new", opts); err != nil {
		t.Fatal(err)
	}
	if got, _ := os.ReadFile(secret); string(got) != "abc" {
		t.Fatalf("written through the link: %q", got)
	}
	if info, _ := os.Lstat(path); info.Mode()&os.ModeSymlink != 0 {
		t.Fatal("the link is still there")
	}

	if runtime.GOOS == "windows" {
		return // no file IDs
	}
	info, _, _ = readAll(t, path, ReadOptions{})
	opts = expect(t, path)
	opts.ExpectFileID = info.FileID
	// Kept, so that the new file cannot get its inode.
	os.Rename(path, path+".old")
	os.WriteFile(path, []byte("new"), 0o644)
	os.Chtimes(path, opts.ExpectModTime, opts.ExpectModTime)
	if _, err := save(path, "x", opts); code(err) != CodeChanged {
		t.Fatalf("another file: %v", err)
	}
}

func TestFailedInPlaceSaveKeepsOldFile(t *testing.T) {
	dir := t.TempDir()
	path := filepath.Join(dir, "f.txt")
	os.WriteFile(path, []byte("old"), 0o644)
	if err := os.Link(path, filepath.Join(dir, "hard")); err != nil {
		t.Skip("no hard links:", err)
	}
	opts := expect(t, path)
	opts.Encoding = "windows-1252"

	if _, err := save(path, "naïve 😀", opts); code(err) != CodeUnsupportedChar {
		t.Fatalf("error %v", err)
	}
	if got, _ := os.ReadFile(path); string(got) != "old" {
		t.Fatalf("file %q", got)
	}
}

func TestSaveStopsWhenCancelled(t *testing.T) {
	dir := t.TempDir()
	path := filepath.Join(dir, "f.txt")
	os.WriteFile(path, []byte("old"), 0o644)
	ctx, cancel := context.WithCancel(context.Background())
	opts := expect(t, path)
	opts.Size = 10
	opts.Next = func(ctx context.Context) ([]byte, error) {
		cancel()
		<-ctx.Done()
		return nil, ctx.Err()
	}
	if _, err := Save(ctx, vfs.Local{}, path, opts); code(err) != localfs.CodeCancelled {
		t.Fatalf("error %v", err)
	}
	if got, _ := os.ReadFile(path); string(got) != "old" {
		t.Fatalf("file %q", got)
	}
}
