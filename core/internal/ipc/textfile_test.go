// SPDX-License-Identifier: MPL-2.0

package ipc

import (
	"os"
	"path/filepath"
	"testing"

	"github.com/DirHatch/dirhatch/core/internal/ipcpb"
	"github.com/DirHatch/dirhatch/core/internal/textfile"
)

func TestFileReadAndWrite(t *testing.T) {
	dir := t.TempDir()
	path := filepath.Join(dir, "notes.txt")
	os.WriteFile(path, []byte("\xEF\xBB\xBFold text"), 0o644)
	c := startAsync(t)

	c.request(2, &ipcpb.Request{Body: &ipcpb.Request_FileRead{FileRead: &ipcpb.FileReadRequest{
		Dir: dir, Name: "notes.txt",
	}}})
	resp, events := c.response(2)
	if resp.GetAck() == nil || len(events) != 2 {
		t.Fatalf("read: %v %v", resp, events)
	}
	started := events[0].GetFileReadStarted()
	if started.GetPath() != path || started.GetEncoding() != "utf-8" || !started.GetBom() ||
		string(events[1].GetFileReadPage().GetData()) != "old text" {
		t.Fatalf("read events %v", events)
	}

	text := []string{"newer ", "text"}
	c.request(3, &ipcpb.Request{Body: &ipcpb.Request_FileWrite{FileWrite: &ipcpb.FileWriteRequest{
		Path: started.GetPath(), Encoding: started.GetEncoding(), Bom: true, Size: 10,
		ExpectSize: started.GetSize(), ExpectModifiedUnixMs: started.GetModifiedUnixMs(),
	}}})
	var saved *ipcpb.FileWriteResponse
	for id := uint64(10); saved == nil; {
		env := c.next()
		switch {
		case env.GetEvent().GetFileWriteNeed() != nil:
			c.request(id, &ipcpb.Request{Body: &ipcpb.Request_FileWriteData{FileWriteData: &ipcpb.FileWriteDataRequest{
				WriteId: 3, Data: []byte(text[0]),
			}}})
			text = text[1:]
			id++
		case env.GetResponse().GetAck() != nil:
		case env.GetId() == 3 && env.GetResponse() != nil:
			if saved = env.GetResponse().GetFileWrite(); saved == nil {
				t.Fatalf("write: %v", env.GetResponse())
			}
		default:
			t.Fatalf("unexpected %v", env)
		}
	}
	got, _ := os.ReadFile(path)
	if string(got) != "\xEF\xBB\xBFnewer text" || saved.GetSize() != uint64(len(got)) {
		t.Fatalf("file %q, response %v", got, saved)
	}

	// The response is the new state: saving with the old one fails (the
	// size differs; the time may not, within the same millisecond).
	c.request(4, &ipcpb.Request{Body: &ipcpb.Request_FileWrite{FileWrite: &ipcpb.FileWriteRequest{
		Path: path, ExpectSize: started.GetSize(), ExpectModifiedUnixMs: started.GetModifiedUnixMs(),
	}}})
	if resp, _ := c.response(4); resp.GetError().GetCode() != textfile.CodeChanged {
		t.Fatalf("stale save: %v", resp)
	}
}
