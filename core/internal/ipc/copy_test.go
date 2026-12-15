// SPDX-License-Identifier: MPL-2.0

package ipc

import (
	"bytes"
	"os"
	"path/filepath"
	"testing"
	"time"

	"github.com/DirHatch/dirhatch/core/internal/ipcpb"
	"github.com/DirHatch/dirhatch/core/internal/localfs"
	"github.com/DirHatch/dirhatch/core/internal/transfer"
)

func copyRequest(src string, names []string, dest string) *ipcpb.Request {
	return &ipcpb.Request{Body: &ipcpb.Request_Copy{Copy: &ipcpb.CopyRequest{
		SrcDir: src, Names: names, Dest: dest,
	}}}
}

func TestCopyAsksPausesAndReports(t *testing.T) {
	root, _ := filepath.EvalSymlinks(t.TempDir())
	src, dst := filepath.Join(root, "src"), filepath.Join(root, "dst")
	os.MkdirAll(src, 0o755)
	os.MkdirAll(dst, 0o755)
	big := bytes.Repeat([]byte("x"), 32<<20)
	os.WriteFile(filepath.Join(src, "big"), big, 0o644)
	os.WriteFile(filepath.Join(dst, "big"), []byte("old"), 0o644)
	c := startAsync(t)

	c.request(2, copyRequest(src, []string{"big"}, dst))
	var question *ipcpb.CopyQuestion
	for question == nil {
		env := c.next()
		if env.GetResponse() != nil {
			t.Fatalf("finished without asking: %v", env.GetResponse())
		}
		question = env.GetEvent().GetCopyQuestion()
	}
	if question.GetKind() != ipcpb.CopyQuestion_KIND_EXISTS || question.GetSrcSize() != int64(len(big)) ||
		question.GetDstSize() != 3 || question.GetDst() != filepath.Join(dst, "big") {
		t.Fatalf("question %v", question)
	}

	// Paused before it starts copying: no response until resumed.
	pause := func(id uint64, paused bool) {
		c.request(id, &ipcpb.Request{Body: &ipcpb.Request_CopyPause{CopyPause: &ipcpb.CopyPauseRequest{
			CopyId: 2, Paused: paused,
		}}})
	}
	pause(3, true)
	if resp, _ := c.response(3); resp.GetAck() == nil {
		t.Fatalf("pause: %v", resp)
	}
	c.request(4, &ipcpb.Request{Body: &ipcpb.Request_CopyAnswer{CopyAnswer: &ipcpb.CopyAnswerRequest{
		CopyId: 2, QuestionId: question.GetQuestionId(), Action: ipcpb.CopyAnswerRequest_ACTION_OVERWRITE,
	}}})
	deadline := time.After(500 * time.Millisecond)
waiting:
	for {
		select {
		case env := <-c.messages:
			if env.GetId() == 2 && env.GetResponse() != nil {
				t.Fatalf("finished while paused: %v", env.GetResponse())
			}
		case <-deadline:
			break waiting
		}
	}
	pause(5, false)
	resp, events := c.response(2)
	if resp.GetCopy().GetFiles() != 1 || resp.GetCopy().GetBytes() != int64(len(big)) {
		t.Fatalf("response %v", resp)
	}
	last := events[len(events)-1].GetCopyProgress()
	if last.GetFilesDone() != 1 || last.GetBytesDone() != int64(len(big)) || last.GetScanning() {
		t.Fatalf("last progress %v", last)
	}
	if got, _ := os.ReadFile(filepath.Join(dst, "big")); !bytes.Equal(got, big) {
		t.Fatal("not overwritten")
	}

	// Errors that stop the copy.
	c.request(6, copyRequest(root, []string{"src"}, src))
	if resp, _ := c.response(6); resp.GetError().GetCode() != transfer.CodeIntoItself {
		t.Fatalf("into itself: %v", resp)
	}
	pause(7, true)
	if resp, _ := c.response(7); resp.GetError().GetCode() != localfs.CodeNotFound {
		t.Fatalf("pause of a finished copy: %v", resp)
	}

	// A direct copy needs two servers.
	direct := copyRequest(src, []string{"big"}, dst)
	direct.GetCopy().Direct = true
	c.request(9, direct)
	if resp, _ := c.response(9); resp.GetError().GetCode() != "direct_failed" {
		t.Fatalf("direct between local folders: %v", resp)
	}

	// Cancel while asking.
	c.request(8, copyRequest(src, []string{"big"}, dst))
	for {
		if env := c.next(); env.GetId() == 8 && env.GetEvent().GetCopyQuestion() != nil {
			break
		}
	}
	c.send(&ipcpb.Envelope{Id: 8, Kind: &ipcpb.Envelope_Cancel{Cancel: &ipcpb.Cancel{}}})
	if resp, _ := c.response(8); resp.GetError().GetCode() != localfs.CodeCancelled {
		t.Fatalf("cancelled: %v", resp)
	}
}

func TestDeleteAndMakeDir(t *testing.T) {
	root, _ := filepath.EvalSymlinks(t.TempDir())
	os.MkdirAll(filepath.Join(root, "tree", "sub"), 0o755)
	os.WriteFile(filepath.Join(root, "tree", "sub", "x"), []byte("x"), 0o644)
	c := startAsync(t)

	mkdir := func(id uint64, p string) *ipcpb.Response {
		c.request(id, &ipcpb.Request{Body: &ipcpb.Request_MakeDir{MakeDir: &ipcpb.MakeDirRequest{Path: p}}})
		resp, _ := c.response(id)
		return resp
	}
	if resp := mkdir(2, filepath.Join(root, "new", "deep")); resp.GetAck() == nil {
		t.Fatalf("make_dir: %v", resp)
	}
	if resp := mkdir(3, filepath.Join(root, "new")); resp.GetError().GetCode() != transfer.CodeExists {
		t.Fatalf("existing: %v", resp)
	}

	c.request(4, &ipcpb.Request{Body: &ipcpb.Request_DeleteFiles{DeleteFiles: &ipcpb.DeleteRequest{
		Dir: root, Names: []string{"tree", "new"},
	}}})
	resp, events := c.response(4)
	if resp.GetCopy().GetFiles() != 5 {
		t.Fatalf("delete: %v", resp)
	}
	if last := events[len(events)-1].GetCopyProgress(); last.GetFilesDone() != 5 || last.GetFilesTotal() != 5 {
		t.Fatalf("progress %v", last)
	}
	if entries, _ := os.ReadDir(root); len(entries) != 0 {
		t.Fatalf("left %d entries", len(entries))
	}
}
