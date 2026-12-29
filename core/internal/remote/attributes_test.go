// SPDX-License-Identifier: MPL-2.0

//go:build unix

package remote

import (
	"context"
	"errors"
	"os"
	"path/filepath"
	"testing"

	"github.com/DirHatch/dirhatch/core/internal/testsshd"
	"github.com/DirHatch/dirhatch/core/internal/transfer"
	"github.com/DirHatch/dirhatch/core/internal/vfs"
)

func TestChangeAttributesOnServer(t *testing.T) {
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
	os.MkdirAll(filepath.Join(root, "tree", "sub"), 0o755)
	os.WriteFile(filepath.Join(root, "tree", "sub", "a"), nil, 0o600)
	os.WriteFile(filepath.Join(root, "outside"), nil, 0o600)
	os.Symlink("../outside", filepath.Join(root, "tree", "link"))

	// The special bits, and links stay as they are (SFTP would follow them),
	// also with a new owner.
	other := uint32(os.Getuid()) + 1
	asked := 0
	ask := func(context.Context, transfer.Question) (transfer.Answer, error) {
		asked++
		return transfer.Answer{Action: transfer.Skip}, nil
	}
	opts := transfer.Options{Src: c.FS(), SrcDir: root, Names: []string{"tree"}, Ask: ask}
	result, err := transfer.Change(context.Background(), opts, transfer.Attributes{ModeMask: 0o7777, Mode: 0o1770,
		Recursive: true, ExecuteIfAny: true})
	if err != nil || result.Files != 3 || result.Skipped != 1 || asked != 0 {
		t.Fatalf("%+v, %v, asked %d", result, err, asked)
	}
	for p, want := range map[string]uint32{"tree": 0o1770, "tree/sub": 0o1770, "outside": 0o600} {
		info, err := c.FS().Lstat(filepath.Join(root, p))
		if err != nil || vfs.UnixMode(info.Mode()) != want {
			t.Errorf("%s: %04o, %v", p, vfs.UnixMode(info.Mode()), err)
		}
	}
	if err := c.FS().Lchown(filepath.Join(root, "tree", "link"), other, 0); !errors.Is(err, errors.ErrUnsupported) {
		t.Fatalf("chown of a link: %v", err)
	}
	if name := c.Accounts().User(0); name != "root" {
		t.Fatalf("user 0 is %q", name)
	}
	me := uint32(os.Getuid())
	if err := c.FS().Lchown(filepath.Join(root, "outside"), me, uint32(os.Getgid())); err != nil {
		t.Fatal(err)
	}
}
