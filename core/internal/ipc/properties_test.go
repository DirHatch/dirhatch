// SPDX-License-Identifier: MPL-2.0

//go:build unix

package ipc

import (
	"os"
	"path/filepath"
	"strconv"
	"syscall"
	"testing"

	"github.com/DirHatch/dirhatch/core/internal/accounts"
	"github.com/DirHatch/dirhatch/core/internal/ipcpb"
	"github.com/DirHatch/dirhatch/core/internal/localfs"
	"github.com/DirHatch/dirhatch/core/internal/testsshd"
)

func TestProperties(t *testing.T) {
	root, _ := filepath.EvalSymlinks(t.TempDir())
	os.MkdirAll(filepath.Join(root, "dir", "sub"), 0o755)
	os.WriteFile(filepath.Join(root, "dir", "sub", "x"), make([]byte, 1000), 0o644)
	os.WriteFile(filepath.Join(root, "a"), make([]byte, 10), 0o644)
	os.WriteFile(filepath.Join(root, "b"), make([]byte, 5), 0o644)
	os.Chmod(filepath.Join(root, "a"), 0o640)
	os.Chmod(filepath.Join(root, "b"), 0o711|os.ModeSetuid)
	os.Chmod(filepath.Join(root, "dir"), 0o755)
	os.Symlink("dir", filepath.Join(root, "link"))
	c := startAsync(t)
	id := uint64(1)
	get := func(dir string, names ...string) *ipcpb.Response {
		id++
		c.request(id, &ipcpb.Request{Body: &ipcpb.Request_Properties{Properties: &ipcpb.PropertiesRequest{
			Dir: dir, Names: names}}})
		resp, _ := c.response(id)
		return resp
	}
	me := uint32(os.Getuid())
	isRoot := me == 0

	p := get(root, "a").GetProperties()
	if p.GetLocation() != root || p.GetName() != "a" || p.GetType() != ipcpb.DirEntry_TYPE_FILE || p.GetSize() != 10 ||
		p.GetModifiedUnixMs() == 0 || p.GetModeAll() != 0o640 || p.GetModeAny() != 0o640 || !p.GetHasMode() ||
		!p.GetSameUser() || p.GetUid() != me || p.GetUser() != (accounts.Local{}).User(me) ||
		!p.GetCanChangeMode() || !p.GetCanChangeGroup() || p.GetCanChangeUser() != isRoot {
		t.Fatalf("one file: %v", p)
	}
	p = get(root, "a", "b", "dir", "link").GetProperties()
	if p.GetName() != "" || p.GetCount() != 4 || p.GetFolders() != 1 || p.GetLinks() != 1 || p.GetSize() != 15 ||
		p.GetModeAll() != 0o600 || p.GetModeAny() != 0o4755 {
		t.Fatalf("several: %v", p)
	}
	p = get(root, "link").GetProperties()
	if p.GetType() != ipcpb.DirEntry_TYPE_SYMLINK || p.GetTargetType() != ipcpb.DirEntry_TYPE_DIRECTORY ||
		p.GetLinkTarget() != "dir" || p.GetHasMode() || p.GetCanChangeMode() || !p.GetCanChangeGroup() {
		t.Fatalf("link: %v", p)
	}
	// The folder itself, also through a link.
	for _, dir := range []string{"dir", "link"} {
		p = get(filepath.Join(root, dir)).GetProperties()
		if p.GetLocation() != root || p.GetName() != "dir" || p.GetType() != ipcpb.DirEntry_TYPE_DIRECTORY {
			t.Fatalf("folder: %v", p)
		}
	}
	if p = get("/").GetProperties(); p.GetName() != "/" || !p.GetHasOwner() || p.GetCanChangeMode() {
		t.Fatalf("/: %v", p)
	}
	if code := get(root, "gone").GetError().GetCode(); code != localfs.CodeNotFound {
		t.Fatalf("missing: %s", code)
	}

	c.request(100, &ipcpb.Request{Body: &ipcpb.Request_Measure{Measure: &ipcpb.MeasureRequest{Dir: root}}})
	resp, _ := c.response(100)
	if m := resp.GetMeasure(); m.GetFiles() != 4 || m.GetFolders() != 3 || m.GetBytes() != 1015 {
		t.Fatalf("measured %v", resp)
	}
}

func TestChangeAttributes(t *testing.T) {
	// With umask 002, the test's own folders are group-writable.
	defer syscall.Umask(syscall.Umask(0o022))
	root, _ := filepath.EvalSymlinks(t.TempDir())
	os.MkdirAll(filepath.Join(root, "dir"), 0o755)
	os.WriteFile(filepath.Join(root, "dir", "x"), nil, 0o600)
	c := startAsync(t)
	id := uint64(1)
	change := func(req *ipcpb.ChangeAttributesRequest) *ipcpb.Response {
		id++
		c.request(id, &ipcpb.Request{Body: &ipcpb.Request_ChangeAttributes{ChangeAttributes: req}})
		resp, _ := c.response(id)
		return resp
	}
	mode := func(p string) os.FileMode {
		info, _ := os.Stat(filepath.Join(root, p))
		return info.Mode().Perm()
	}
	resp := change(&ipcpb.ChangeAttributesRequest{Dir: root, Names: []string{"dir"}, ModeMask: 0o777, Mode: 0o775,
		Group: strconv.Itoa(os.Getgid()), Recursive: true, ExecuteIfAny: true})
	if resp.GetCopy().GetFiles() != 2 || mode("dir") != 0o775 || mode("dir/x") != 0o664 {
		t.Fatalf("%v, modes %v %v", resp, mode("dir"), mode("dir/x"))
	}
	// Without names: the folder itself.
	if resp = change(&ipcpb.ChangeAttributesRequest{Dir: filepath.Join(root, "dir"), ModeMask: 0o777, Mode: 0o700}); resp.GetCopy().GetFiles() != 1 || mode("dir") != 0o700 {
		t.Fatalf("%v, mode %v", resp, mode("dir"))
	}
	// Also if its parent can be entered but not read.
	os.MkdirAll(filepath.Join(root, "home", "me", "sub"), 0o755)
	os.Chmod(filepath.Join(root, "home"), 0o311)
	defer os.Chmod(filepath.Join(root, "home"), 0o755)
	resp = change(&ipcpb.ChangeAttributesRequest{Dir: filepath.Join(root, "home", "me"), ModeMask: 0o777, Mode: 0o700, Recursive: true})
	if resp.GetCopy().GetFiles() != 2 || mode("home/me") != 0o700 || mode("home/me/sub") != 0o700 {
		t.Fatalf("%v, modes %v %v", resp, mode("home/me"), mode("home/me/sub"))
	}
	for want, req := range map[string]*ipcpb.ChangeAttributesRequest{
		CodeUnknownUser:  {Dir: root, Names: []string{"dir"}, User: "no such user"},
		CodeUnknownGroup: {Dir: root, Names: []string{"dir"}, Group: "no such group"},
		CodeUnsupported:  {Dir: "/", ModeMask: 0o777, Mode: 0o777},
	} {
		if resp = change(req); resp.GetError().GetCode() != want {
			t.Errorf("%s: %v", want, resp)
		}
	}
}

// Signed in as root, a change in a folder that others can change asks first.
func TestChangeAttributesAsServerRoot(t *testing.T) {
	root, _ := filepath.EvalSymlinks(t.TempDir())
	os.WriteFile(filepath.Join(root, "f"), nil, 0o600)
	os.Chmod(root, 0o777)
	server, err := testsshd.Start(testsshd.Options{User: "root", Password: "secret", Root: root})
	if err != nil {
		t.Fatal(err)
	}
	defer server.Close()
	useHome(t, server)
	c := startAsync(t)
	c.request(2, &ipcpb.Request{Body: &ipcpb.Request_Connect{Connect: &ipcpb.ConnectRequest{Destination: "root@test"}}})
	answers := map[ipcpb.ConnectPrompt_Kind]string{
		ipcpb.ConnectPrompt_KIND_HOST_KEY: "yes",
		ipcpb.ConnectPrompt_KIND_PASSWORD: "secret",
	}
	// next returns request id's next message that matters here.
	next := func(id uint64) *ipcpb.Envelope {
		for {
			env := c.next()
			if env.GetId() == id && (env.GetResponse() != nil || env.GetEvent().GetConnectPrompt() != nil ||
				env.GetEvent().GetCopyQuestion() != nil) {
				return env
			}
		}
	}
	env := next(2)
	for id := uint64(100); env.GetResponse() == nil; id++ {
		prompt := env.GetEvent().GetConnectPrompt()
		c.request(id, &ipcpb.Request{Body: &ipcpb.Request_ConnectAnswer{ConnectAnswer: &ipcpb.ConnectAnswerRequest{
			ConnectId: 2, PromptId: prompt.GetPromptId(), Answer: answers[prompt.GetKind()]}}})
		env = next(2)
	}
	connection := env.GetResponse().GetConnect().GetConnectionId()
	if connection == 0 {
		t.Fatalf("connect: %v", env)
	}
	c.request(3, &ipcpb.Request{Body: &ipcpb.Request_ChangeAttributes{ChangeAttributes: &ipcpb.ChangeAttributesRequest{
		ConnectionId: connection, Dir: root, Names: []string{"f"}, ModeMask: 0o777, Mode: 0o644}}})
	question := next(3).GetEvent().GetCopyQuestion()
	if question.GetKind() != ipcpb.CopyQuestion_KIND_UNSAFE {
		t.Fatalf("question %v", question)
	}
	c.request(4, &ipcpb.Request{Body: &ipcpb.Request_CopyAnswer{CopyAnswer: &ipcpb.CopyAnswerRequest{
		CopyId: 3, QuestionId: question.GetQuestionId(), Action: ipcpb.CopyAnswerRequest_ACTION_SKIP}}})
	resp := next(3).GetResponse()
	if info, _ := os.Stat(filepath.Join(root, "f")); resp.GetCopy() == nil || info.Mode().Perm() != 0o600 {
		t.Fatalf("%v, mode %v", resp, info.Mode())
	}
}
