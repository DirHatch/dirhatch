// SPDX-License-Identifier: MPL-2.0

package remote

import (
	"bytes"
	"context"
	"crypto/rand"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
	"time"

	"github.com/pkg/sftp"

	"github.com/DirHatch/dirhatch/core/internal/testsshd"
	"github.com/DirHatch/dirhatch/core/internal/transfer"
)

// opensshSFTPServer returns an OpenSSH sftp-server with copy-data, or skips
// the test.
func opensshSFTPServer(t *testing.T) string {
	t.Helper()
	for _, p := range []string{"/usr/libexec/sftp-server", "/usr/lib/openssh/sftp-server",
		"/usr/libexec/openssh/sftp-server", "/usr/lib/ssh/sftp-server"} {
		cmd := exec.Command(p)
		w, err1 := cmd.StdinPipe()
		r, err2 := cmd.StdoutPipe()
		if err1 != nil || err2 != nil || cmd.Start() != nil {
			continue
		}
		found := false
		if client, err := sftp.NewClientPipe(r, w); err == nil {
			_, found = client.HasExtension("copy-data")
			client.Close()
		} else {
			w.Close()
		}
		cmd.Wait()
		if found {
			return p
		}
	}
	t.Skip("no OpenSSH sftp-server with copy-data (OpenSSH 9.0 or newer)")
	return ""
}

func serverCopyConnection(t *testing.T, opts testsshd.Options) (*Connection, string) {
	t.Helper()
	if runtime.GOOS == "windows" {
		t.Skip("server paths are this computer's paths in the test")
	}
	root, err := filepath.EvalSymlinks(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	opts.Password, opts.Root = "secret", root
	server := startServer(t, opts)
	e := newEnv(t, map[string]*testsshd.Server{"test": server}, "")
	e.trust(t, server, server.HostKey.PublicKey())
	c, err := connect(t, e, "test", &scripted{answers: map[PromptKind][]string{PromptPassword: {"secret"}}})
	if err != nil {
		t.Fatal(err)
	}
	return c, root
}

var stopAtQuestion = func(context.Context, transfer.Question) (transfer.Answer, error) {
	return transfer.Answer{}, transfer.ErrCancelled
}

// testServerCopy copies a folder on c's server with a ServerCopier, then
// cancels a copy, and returns the copier.
func testServerCopy(t *testing.T, c *Connection, root string) *ServerCopier {
	t.Helper()
	chunk, interval := copyChunk, transfer.ProgressInterval
	copyChunk, transfer.ProgressInterval = 1<<20, 0
	t.Cleanup(func() { copyChunk, transfer.ProgressInterval = chunk, interval })

	src := filepath.Join(root, "src", "tree")
	os.MkdirAll(filepath.Join(src, "sub"), 0o755)
	big := make([]byte, 8<<20+123)
	rand.Read(big)
	old := time.Date(2021, 1, 2, 3, 4, 5, 0, time.UTC)
	files := map[string]struct {
		data []byte
		mode fs.FileMode
	}{
		"big.bin":       {big, 0o640},
		"exact.bin":     {bytes.Repeat([]byte("x"), 2<<20), 0o604}, // whole requests only
		"tail.bin":      {big[:3<<20-1000], 0o755},                 // ends in a request's last 64 KiB
		"empty":         {nil, 0o600},
		"sub/small.txt": {[]byte("small"), 0o644},
	}
	var total int64
	for name, f := range files {
		p := filepath.Join(src, name)
		os.WriteFile(p, f.data, 0o600)
		os.Chmod(p, f.mode)
		os.Chtimes(p, old, old)
		total += int64(len(f.data))
	}
	os.Symlink("sub/small.txt", filepath.Join(src, "link"))

	copier := c.ServerCopier()
	t.Cleanup(copier.Close)
	dst := filepath.Join(root, "dst")
	os.Mkdir(dst, 0o755)
	var last transfer.Progress
	result, err := transfer.Run(context.Background(), transfer.Options{
		Src: c.FS(), SrcDir: filepath.Dir(src), Names: []string{"tree"}, Dst: c.FS(), Dest: dst,
		SameFS: true, Copier: copier, Ask: stopAtQuestion,
		Progress: func(p transfer.Progress) { last = p },
	})
	if err != nil {
		t.Fatal(err)
	}
	if result.Bytes != total || result.Files != int64(len(files)+1) || !last.OnServer || last.BytesDone != total {
		t.Fatalf("result %+v, progress %+v", result, last)
	}
	for name, f := range files {
		p := filepath.Join(dst, "tree", name)
		data, err := os.ReadFile(p)
		info, _ := os.Stat(p)
		if err != nil || !bytes.Equal(data, f.data) || info.Mode().Perm() != f.mode || !info.ModTime().Equal(old) {
			t.Fatalf("%s: %d bytes, %v (%v)", name, len(data), info, err)
		}
	}
	if target, _ := os.Readlink(filepath.Join(dst, "tree", "link")); target != "sub/small.txt" {
		t.Fatalf("link %q", target)
	}
	checkNoTemporaryFiles(t, dst)

	// Another user who can change the folder swaps the new file for a link:
	// the copy goes on writing to its own file, not to the link's target.
	victim := filepath.Join(root, "victim")
	os.WriteFile(victim, []byte("keep"), 0o600)
	swapped := filepath.Join(root, "swapped")
	os.Mkdir(swapped, 0o755)
	done := false
	transfer.Run(context.Background(), transfer.Options{
		Src: c.FS(), SrcDir: src, Names: []string{"big.bin"}, Dst: c.FS(), Dest: swapped,
		SameFS: true, Copier: copier, Ask: stopAtQuestion,
		Progress: func(p transfer.Progress) {
			if p.BytesDone == 0 || done {
				return
			}
			done = true
			matches, _ := filepath.Glob(filepath.Join(swapped, ".big.bin.dirhatch-*"))
			for _, m := range matches {
				os.Rename(m, m+".moved")
				os.Symlink(victim, m)
			}
		},
	})
	if data, _ := os.ReadFile(victim); !done || string(data) != "keep" {
		t.Fatalf("the link's target has %d bytes", len(data))
	}

	// A cancelled copy leaves nothing behind.
	cancelled := filepath.Join(root, "cancelled")
	os.Mkdir(cancelled, 0o755)
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	_, err = transfer.Run(ctx, transfer.Options{
		Src: c.FS(), SrcDir: src, Names: []string{"big.bin"}, Dst: c.FS(), Dest: cancelled,
		SameFS: true, Copier: copier, Ask: stopAtQuestion,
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
	if entries, _ := os.ReadDir(cancelled); len(entries) != 0 {
		t.Fatalf("left behind: %v", entries)
	}
	return copier
}

func checkNoTemporaryFiles(t *testing.T, dir string) {
	t.Helper()
	filepath.WalkDir(dir, func(p string, d fs.DirEntry, err error) error {
		if err == nil && strings.Contains(d.Name(), ".dirhatch-") {
			t.Fatalf("left behind: %s", p)
		}
		return nil
	})
}

func TestServerCopyWithCopyData(t *testing.T) {
	c, root := serverCopyConnection(t, testsshd.Options{SFTPServer: opensshSFTPServer(t)})
	if copier := testServerCopy(t, c, root); copier.data == nil {
		t.Fatal("copy-data was not used")
	}
}

func TestServerCopyWithShell(t *testing.T) {
	// The built-in SFTP server has no copy-data.
	c, root := serverCopyConnection(t, testsshd.Options{})
	if copier := testServerCopy(t, c, root); copier.data != nil || copier.shell == nil {
		t.Fatal("the shell was not used")
	}
}

// fakeModes passes SFTP replies from src to dst, showing files with the mode
// 0664 like a file system mounted with fixed modes (NTFS with fmask=0113):
// in every ATTRS reply, or only in the first one.
func fakeModes(dst io.WriteCloser, src io.Reader, always bool) {
	defer dst.Close()
	first := true
	for {
		var size [4]byte
		if _, err := io.ReadFull(src, size[:]); err != nil {
			return
		}
		body := make([]byte, binary.BigEndian.Uint32(size[:]))
		if _, err := io.ReadFull(src, body); err != nil {
			return
		}
		// Type, ID, flags, then the attributes that the flags name.
		if body[0] == fxpAttrs && (always || first) {
			first = false
			flags := binary.BigEndian.Uint32(body[5:])
			at := 9
			if flags&attrSize != 0 {
				at += 8
			}
			if flags&attrUIDGID != 0 {
				at += 8
			}
			if flags&attrPermissions != 0 {
				binary.BigEndian.PutUint32(body[at:], binary.BigEndian.Uint32(body[at:])&^0o777|0o664)
			}
		}
		dst.Write(size[:])
		dst.Write(body)
	}
}

// Where no file can be made private (fixed modes), copying through this
// computer would not make one either: the copy stays on the server. But if
// the server ignored the mode on a file system that keeps it, the file is
// copied through this computer, which writes it privately.
func TestServerCopyOnFixedModes(t *testing.T) {
	program := opensshSFTPServer(t)
	root, err := filepath.EvalSymlinks(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	start := func() (io.WriteCloser, io.Reader, func()) {
		cmd := exec.Command(program, "-d", root)
		in, _ := cmd.StdinPipe()
		out, _ := cmd.StdoutPipe()
		if err := cmd.Start(); err != nil {
			t.Fatal(err)
		}
		return in, out, func() { in.Close(); cmd.Wait() }
	}
	in, out, stop := start()
	defer stop()
	client, err := sftp.NewClientPipe(out, in)
	if err != nil {
		t.Fatal(err)
	}
	c := &Connection{sftp: client, Home: root, lost: make(chan struct{})}

	data := bytes.Repeat([]byte("dirhatch"), 1000)
	os.WriteFile(filepath.Join(root, "a.bin"), data, 0o644)
	os.Chmod(filepath.Join(root, "a.bin"), 0o644)
	for _, fixed := range []bool{true, false} {
		in, out, stop := start()
		replies, faked := io.Pipe()
		go fakeModes(faked, out, fixed)
		copier := &ServerCopier{c: c, started: true, data: c.startCopyChannel(context.Background(), in, replies, stop)}
		if copier.data == nil {
			t.Fatal("no copy channel")
		}
		target := filepath.Join(root, fmt.Sprintf("fixed-%v.bin", fixed))
		var last transfer.Progress
		_, err := transfer.Run(context.Background(), transfer.Options{
			Src: c.FS(), SrcDir: root, Names: []string{"a.bin"}, Dst: c.FS(), Dest: target,
			SameFS: true, Copier: copier, Ask: stopAtQuestion,
			Progress: func(p transfer.Progress) { last = p },
		})
		copier.Close()
		if got, _ := os.ReadFile(target); err != nil || !bytes.Equal(got, data) || last.OnServer != fixed {
			t.Fatalf("fixed %v: %d bytes, on the server %v (%v)", fixed, len(got), last.OnServer, err)
		}
	}
	checkNoTemporaryFiles(t, root)
}

// Without copy-data and a shell, the data goes through this computer.
func TestServerCopyThroughThisComputer(t *testing.T) {
	t.Setenv("SHELL", filepath.Join(t.TempDir(), "missing"))
	c, root := serverCopyConnection(t, testsshd.Options{})
	os.WriteFile(filepath.Join(root, "a.txt"), []byte("data"), 0o640)
	copier := c.ServerCopier()
	defer copier.Close()
	var last transfer.Progress
	_, err := transfer.Run(context.Background(), transfer.Options{
		Src: c.FS(), SrcDir: root, Names: []string{"a.txt"}, Dst: c.FS(), Dest: filepath.Join(root, "b.txt"),
		SameFS: true, Copier: copier, Ask: stopAtQuestion,
		Progress: func(p transfer.Progress) { last = p },
	})
	if err != nil {
		t.Fatal(err)
	}
	data, err := os.ReadFile(filepath.Join(root, "b.txt"))
	if err != nil || string(data) != "data" || last.OnServer || copier.data != nil || copier.shell != nil {
		t.Fatalf("%q, %v, progress %+v", data, err, last)
	}
	checkNoTemporaryFiles(t, root)
}
