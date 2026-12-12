// SPDX-License-Identifier: MPL-2.0

package ipc

import (
	"context"
	"fmt"
	"io"
	"log/slog"
	"os"
	"path/filepath"
	"testing"
	"time"

	"google.golang.org/protobuf/proto"

	"github.com/DirHatch/dirhatch/core/internal/ipcpb"
)

type testClient struct {
	t      *testing.T
	toCore *io.PipeWriter
	fromUI *io.PipeReader
	done   chan error
}

func startServer(t *testing.T) *testClient {
	t.Helper()
	inR, inW := io.Pipe()
	outR, outW := io.Pipe()
	srv := NewServer(inR, outW, slog.New(slog.DiscardHandler), "build-1", "1.2.3")
	c := &testClient{t: t, toCore: inW, fromUI: outR, done: make(chan error, 1)}
	go func() {
		c.done <- srv.Serve(context.Background())
		outW.Close()
	}()
	t.Cleanup(func() { inW.Close() })
	return c
}

func (c *testClient) call(id uint64, req *ipcpb.Request) *ipcpb.Response {
	c.t.Helper()
	resp, events := c.callCollect(id, req)
	if len(events) != 0 {
		c.t.Fatalf("unexpected events %v", events)
	}
	return resp
}

// callCollect sends a request and reads its events until the response.
func (c *testClient) callCollect(id uint64, req *ipcpb.Request) (*ipcpb.Response, []*ipcpb.Event) {
	c.t.Helper()
	payload, err := proto.Marshal(&ipcpb.Envelope{Id: id, Kind: &ipcpb.Envelope_Request{Request: req}})
	if err != nil {
		c.t.Fatal(err)
	}
	if err := WriteFrame(c.toCore, payload); err != nil {
		c.t.Fatal(err)
	}
	var events []*ipcpb.Event
	for {
		frame, err := ReadFrame(c.fromUI)
		if err != nil {
			c.t.Fatal(err)
		}
		env := &ipcpb.Envelope{}
		if err := proto.Unmarshal(frame, env); err != nil {
			c.t.Fatal(err)
		}
		if env.GetId() != id {
			c.t.Fatalf("message id %d, want %d", env.GetId(), id)
		}
		if ev := env.GetEvent(); ev != nil {
			events = append(events, ev)
			continue
		}
		return env.GetResponse(), events
	}
}

func hello(buildID string) *ipcpb.Request {
	return &ipcpb.Request{Body: &ipcpb.Request_Hello{Hello: &ipcpb.HelloRequest{BuildId: buildID}}}
}

func ping() *ipcpb.Request {
	return &ipcpb.Request{Body: &ipcpb.Request_Ping{Ping: &ipcpb.PingRequest{}}}
}

func TestHelloThenPing(t *testing.T) {
	c := startServer(t)

	resp := c.call(1, hello("build-1"))
	if got := resp.GetHello().GetVersion(); got != "1.2.3" {
		t.Fatalf("version %q, want 1.2.3 (response %v)", got, resp)
	}
	if resp := c.call(2, ping()); resp.GetPing() == nil {
		t.Fatalf("want ping response, got %v", resp)
	}
}

func TestRequestErrors(t *testing.T) {
	c := startServer(t)

	if got := c.call(1, ping()).GetError().GetCode(); got != CodeHelloRequired {
		t.Fatalf("ping before hello: code %q, want %q", got, CodeHelloRequired)
	}
	if got := c.call(2, hello("other-build")).GetError().GetCode(); got != CodeBuildMismatch {
		t.Fatalf("wrong build: code %q, want %q", got, CodeBuildMismatch)
	}
	if got := c.call(3, ping()).GetError().GetCode(); got != CodeHelloRequired {
		t.Fatalf("ping after failed hello: code %q, want %q", got, CodeHelloRequired)
	}
	c.call(4, hello("build-1"))
	if got := c.call(5, &ipcpb.Request{}).GetError().GetCode(); got != CodeUnsupported {
		t.Fatalf("empty request: code %q, want %q", got, CodeUnsupported)
	}
}

func TestServeStopsWhenInputCloses(t *testing.T) {
	c := startServer(t)
	c.toCore.Close()
	select {
	case err := <-c.done:
		if err != nil {
			t.Fatalf("Serve returned %v, want nil", err)
		}
	case <-time.After(5 * time.Second):
		t.Fatal("Serve did not stop after input closed")
	}
}

func listDirRequest(path, child string) *ipcpb.Request {
	return &ipcpb.Request{Body: &ipcpb.Request_ListDir{ListDir: &ipcpb.ListDirRequest{Path: path, Child: child}}}
}

func TestListDir(t *testing.T) {
	dir := t.TempDir()
	const files = 450 // more than one page
	for i := range files {
		if err := os.WriteFile(filepath.Join(dir, fmt.Sprint(i)), nil, 0o644); err != nil {
			t.Fatal(err)
		}
	}
	c := startServer(t)
	c.call(1, hello("build-1"))

	resp, events := c.callCollect(2, listDirRequest(filepath.Dir(dir), filepath.Base(dir)))
	if got := resp.GetListDir().GetCount(); got != files {
		t.Fatalf("count %d, want %d (response %v)", got, files, resp)
	}
	started := events[0].GetListDirStarted()
	if started == nil || started.GetPath() != dir || !started.GetHasParent() {
		t.Fatalf("first event %v, want started for %s", events[0], dir)
	}
	received := 0
	for _, ev := range events[1:] {
		received += len(ev.GetListDirPage().GetEntries())
	}
	if received != files || len(events) < 3 {
		t.Fatalf("got %d entries in %d pages, want %d in several", received, len(events)-1, files)
	}

	resp, events = c.callCollect(3, listDirRequest(dir, "missing"))
	if resp.GetError().GetCode() != "not_found" || len(events) != 0 {
		t.Fatalf("missing folder: response %v, events %v", resp, events)
	}
}

func (c *testClient) send(id uint64, req *ipcpb.Request) {
	c.t.Helper()
	payload, err := proto.Marshal(&ipcpb.Envelope{Id: id, Kind: &ipcpb.Envelope_Request{Request: req}})
	if err != nil {
		c.t.Fatal(err)
	}
	if err := WriteFrame(c.toCore, payload); err != nil {
		c.t.Fatal(err)
	}
}

func (c *testClient) receive() *ipcpb.Envelope {
	c.t.Helper()
	frame, err := ReadFrame(c.fromUI)
	if err != nil {
		c.t.Fatal(err)
	}
	env := &ipcpb.Envelope{}
	if err := proto.Unmarshal(frame, env); err != nil {
		c.t.Fatal(err)
	}
	return env
}

func TestTerminal(t *testing.T) {
	c := startServer(t)
	c.call(1, hello("build-1"))

	c.send(2, &ipcpb.Request{Body: &ipcpb.Request_TerminalOpen{TerminalOpen: &ipcpb.TerminalOpenRequest{
		Cwd: t.TempDir(), Cols: 80, Rows: 24,
	}}})
	first := c.receive()
	if first.GetId() != 2 || first.GetEvent().GetTerminalStarted() == nil {
		t.Fatalf("first message %v, want terminal started", first)
	}

	resize := &ipcpb.Request{Body: &ipcpb.Request_TerminalResize{TerminalResize: &ipcpb.TerminalResizeRequest{
		TerminalId: 2, Cols: 100, Rows: 30,
	}}}
	input := &ipcpb.Request{Body: &ipcpb.Request_TerminalInput{TerminalInput: &ipcpb.TerminalInputRequest{
		TerminalId: 2, Data: []byte("exit 7\r"),
	}}}
	// The test pipe has no buffer: keep reading while these are written.
	go func() {
		for id, req := range map[uint64]*ipcpb.Request{3: resize, 4: input} {
			payload, _ := proto.Marshal(&ipcpb.Envelope{Id: id, Kind: &ipcpb.Envelope_Request{Request: req}})
			if err := WriteFrame(c.toCore, payload); err != nil {
				t.Error(err)
			}
		}
	}()

	acks := 0
	for {
		env := c.receive()
		switch {
		case env.GetId() == 3 || env.GetId() == 4:
			if env.GetResponse().GetTerminalAck() == nil {
				t.Fatalf("request %d: %v, want ack", env.GetId(), env)
			}
			acks++
		case env.GetId() == 2 && env.GetEvent() != nil:
			if env.GetEvent().GetTerminalOutput() == nil {
				t.Fatalf("unexpected event %v", env)
			}
		case env.GetId() == 2:
			if code := env.GetResponse().GetTerminalExited().GetExitCode(); code != 7 || acks != 2 {
				t.Fatalf("exit code %d (want 7), acks %d (want 2): %v", code, acks, env)
			}
			if got := c.call(5, input).GetError().GetCode(); got != "not_found" {
				t.Fatalf("input after exit: code %q, want not_found", got)
			}
			return
		default:
			t.Fatalf("unexpected message %v", env)
		}
	}
}
