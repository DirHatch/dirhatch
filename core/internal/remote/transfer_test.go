// SPDX-License-Identifier: MPL-2.0

package remote

import (
	"bytes"
	"context"
	"errors"
	"io"
	"net"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
	"time"

	"github.com/pkg/sftp"

	"github.com/DirHatch/dirhatch/core/internal/localfs"
	"github.com/DirHatch/dirhatch/core/internal/testsshd"
	"github.com/DirHatch/dirhatch/core/internal/textfile"
	"github.com/DirHatch/dirhatch/core/internal/transfer"
	"github.com/DirHatch/dirhatch/core/internal/vfs"
)

func TestTransferWithServer(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("server paths are this computer's paths in the test")
	}
	root, err := filepath.EvalSymlinks(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	server := startServer(t, testsshd.Options{Password: "secret", Root: root})
	e := newEnv(t, map[string]*testsshd.Server{"test": server}, "")
	e.trust(t, server, server.HostKey.PublicKey())
	open := func() *Connection {
		c, err := connect(t, e, "test", &scripted{answers: map[PromptKind][]string{PromptPassword: {"secret"}}})
		if err != nil {
			t.Fatal(err)
		}
		return c
	}
	c1, c2 := open(), open()

	dir := func(name string) string {
		p := filepath.Join(root, name)
		os.MkdirAll(p, 0o755)
		return p
	}
	local, up, down, other := dir("local"), dir("up"), dir("down"), dir("other")
	big := bytes.Repeat([]byte("dirhatch"), 1<<20) // 8 MiB: many SFTP packets
	old := time.Date(2021, 1, 2, 3, 4, 5, 0, time.UTC)
	os.MkdirAll(filepath.Join(local, "tree", "sub"), 0o755)
	os.WriteFile(filepath.Join(local, "tree", "big.bin"), big, 0o640)
	os.WriteFile(filepath.Join(local, "tree", "sub", "small.txt"), []byte("small"), 0o644)
	os.Chtimes(filepath.Join(local, "tree", "big.bin"), old, old)
	os.Symlink("sub/small.txt", filepath.Join(local, "tree", "link"))

	ask := func(context.Context, transfer.Question) (transfer.Answer, error) {
		return transfer.Answer{}, transfer.ErrCancelled
	}
	copyTree := func(src, dst vfs.FS, from, to string, move, same bool) transfer.Result {
		t.Helper()
		result, err := transfer.Run(context.Background(), transfer.Options{
			Src: src, SrcDir: from, Names: []string{"tree"}, Dst: dst, Dest: to,
			Move: move, SameFS: same, Ask: ask,
		})
		if err != nil {
			t.Fatal(err)
		}
		return result
	}
	check := func(dir string) {
		t.Helper()
		got, err := os.ReadFile(filepath.Join(dir, "tree", "big.bin"))
		if err != nil || !bytes.Equal(got, big) {
			t.Fatalf("%s: big.bin differs (%v)", dir, err)
		}
		info, _ := os.Stat(filepath.Join(dir, "tree", "big.bin"))
		if !info.ModTime().Equal(old) || info.Mode().Perm() != 0o640 {
			t.Fatalf("%s: mtime %v mode %v", dir, info.ModTime(), info.Mode())
		}
		if target, _ := os.Readlink(filepath.Join(dir, "tree", "link")); target != "sub/small.txt" {
			t.Fatalf("%s: link %q", dir, target)
		}
		if data, _ := os.ReadFile(filepath.Join(dir, "tree", "sub", "small.txt")); string(data) != "small" {
			t.Fatalf("%s: small.txt %q", dir, data)
		}
	}

	// Upload, download, and from one connection to another.
	copyTree(vfs.Local{}, c1.FS(), local, up, false, false)
	check(up)
	copyTree(c1.FS(), vfs.Local{}, up, down, false, false)
	check(down)
	copyTree(c1.FS(), c2.FS(), up, other, false, false)
	check(other)

	// A move on the server renames.
	moved := dir("moved")
	if result := copyTree(c1.FS(), c1.FS(), other, moved, true, true); result.Bytes != 0 {
		t.Fatalf("copied %d bytes instead of renaming", result.Bytes)
	}
	check(moved)
	if _, err := os.Stat(filepath.Join(other, "tree")); !errors.Is(err, os.ErrNotExist) {
		t.Fatal("not moved")
	}

	// New folders and deleting on the server.
	if err := transfer.MakeDir(c1.FS(), filepath.Join(moved, "new", "deep")); err != nil {
		t.Fatal(err)
	}
	if info, err := os.Stat(filepath.Join(moved, "new", "deep")); err != nil || !info.IsDir() {
		t.Fatalf("folder not created: %v", err)
	}
	result, err := transfer.Remove(context.Background(), transfer.Options{
		Src: c1.FS(), SrcDir: moved, Names: []string{"tree", "new"}, Ask: ask,
	})
	if err != nil || result.Files != 7 {
		t.Fatalf("remove: %+v, %v", result, err)
	}
	if entries, _ := os.ReadDir(moved); len(entries) != 0 {
		t.Fatalf("left %d entries", len(entries))
	}

	// A cancelled upload leaves nothing behind.
	interval := transfer.ProgressInterval
	transfer.ProgressInterval = 0
	defer func() { transfer.ProgressInterval = interval }()
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	cancelled := dir("cancelled")
	_, err = transfer.Run(ctx, transfer.Options{
		Src: vfs.Local{}, SrcDir: filepath.Join(local, "tree"), Names: []string{"big.bin"},
		Dst: c1.FS(), Dest: cancelled, Ask: ask,
		Progress: func(p transfer.Progress) {
			if p.BytesDone > 0 {
				cancel()
			}
		},
	})
	var te *transfer.Error
	if !errors.As(err, &te) || te.Code != transfer.CodeCancelled {
		t.Fatalf("error %v", err)
	}
	entries, _ := os.ReadDir(cancelled)
	var names []string
	for _, e := range entries {
		names = append(names, e.Name())
	}
	if len(names) != 0 {
		t.Fatalf("left behind: %s", strings.Join(names, ", "))
	}
}

func TestTextFileWithServer(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("server paths are this computer's paths in the test")
	}
	root, err := filepath.EvalSymlinks(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	server := startServer(t, testsshd.Options{Password: "secret", Root: root})
	e := newEnv(t, map[string]*testsshd.Server{"test": server}, "")
	e.trust(t, server, server.HostKey.PublicKey())
	c, err := connect(t, e, "test", &scripted{answers: map[PromptKind][]string{PromptPassword: {"secret"}}})
	if err != nil {
		t.Fatal(err)
	}
	path := filepath.Join(root, "f.txt")
	os.WriteFile(path, []byte("caf\xE9"), 0o600)

	var info textfile.Info
	var text []byte
	err = textfile.Read(context.Background(), c.FS(), path, textfile.ReadOptions{},
		func(i textfile.Info) error { info = i; return nil },
		func(data []byte) error { text = append(text, data...); return nil })
	if err != nil || string(text) != "café" || info.Encoding != "windows-1252" {
		t.Fatalf("read %q %+v: %v", text, info, err)
	}

	next := "naïve"
	saved, err := textfile.Save(context.Background(), c.FS(), path, textfile.SaveOptions{
		Encoding: info.Encoding, Size: int64(len(next)),
		ExpectSize: info.Size, ExpectModTime: info.ModTime,
		Next: func(context.Context) ([]byte, error) { return []byte(next), nil },
	})
	if err != nil {
		t.Fatal(err)
	}
	if got := mustRead(t, path); got != "na\xEFve" || saved.Mode().Perm() != 0o600 {
		t.Fatalf("file %q, mode %v", got, saved.Mode())
	}
	if entries, _ := os.ReadDir(root); len(entries) != 1 {
		t.Fatalf("left files behind: %v", entries)
	}
}

// hostileServer lists "x/.." in its folders, which the SFTP package turns
// into "..", and has a file in the root folder.
type hostileServer struct{}

type hostileInfo struct {
	name string
	mode os.FileMode
}

func (i hostileInfo) Name() string       { return i.name }
func (i hostileInfo) Size() int64        { return 5 }
func (i hostileInfo) Mode() os.FileMode  { return i.mode }
func (i hostileInfo) ModTime() time.Time { return time.Unix(0, 0) }
func (i hostileInfo) IsDir() bool        { return i.mode.IsDir() }
func (i hostileInfo) Sys() any           { return nil }

type infoList []os.FileInfo

func (l infoList) ListAt(out []os.FileInfo, offset int64) (int, error) {
	n := copy(out, l[min(int(offset), len(l)):])
	if n < len(out) {
		return n, io.EOF
	}
	return n, nil
}

func (hostileServer) Filelist(r *sftp.Request) (sftp.ListerAt, error) {
	dir, file := hostileInfo{"x/..", os.ModeDir | 0o755}, hostileInfo{"evil.txt", 0o644}
	switch {
	case r.Method == "List" && r.Filepath == "/":
		return infoList{file}, nil
	case r.Method == "List":
		return infoList{dir, file}, nil
	case strings.HasSuffix(r.Filepath, file.name):
		return infoList{file}, nil
	}
	return infoList{dir}, nil
}

func (hostileServer) Fileread(*sftp.Request) (io.ReaderAt, error) {
	return strings.NewReader("evil!"), nil
}

// A server cannot make a copy write outside the destination folder.
func TestHostileServerNames(t *testing.T) {
	near, far := net.Pipe()
	server := sftp.NewRequestServer(far, sftp.Handlers{FileGet: hostileServer{}, FileList: hostileServer{}})
	go server.Serve()
	defer server.Close()
	client, err := sftp.NewClientPipe(near, near)
	if err != nil {
		t.Fatal(err)
	}
	c := &Connection{sftp: client, Home: "/", lost: make(chan struct{})}

	home := t.TempDir()
	downloads := filepath.Join(home, "Downloads")
	os.Mkdir(downloads, 0o755)
	asked := 0
	result, err := transfer.Run(context.Background(), transfer.Options{
		Src: c.FS(), SrcDir: "/share", Names: []string{"loot"}, Dst: vfs.Local{}, Dest: downloads,
		Ask: func(_ context.Context, q transfer.Question) (transfer.Answer, error) {
			asked++
			return transfer.Answer{Action: transfer.Skip}, nil
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	for _, dir := range []string{home, downloads} {
		if _, err := os.Stat(filepath.Join(dir, "evil.txt")); err == nil {
			t.Fatalf("the server wrote into %s", dir)
		}
	}
	if _, err := os.Stat(filepath.Join(downloads, "loot", "evil.txt")); err != nil || asked != 1 || result.Files != 1 {
		t.Fatalf("%v, asked %d, result %+v", err, asked, result)
	}

	// The panel does not show such a name.
	var names []string
	if _, err := c.List(context.Background(), "/share", localfs.DefaultListOptions, func() error { return nil },
		func(entries []localfs.Entry) error {
			for _, e := range entries {
				names = append(names, e.Name)
			}
			return nil
		}); err != nil {
		t.Fatal(err)
	}
	if len(names) != 1 || names[0] != "evil.txt" {
		t.Fatalf("listed %q", names)
	}
}
