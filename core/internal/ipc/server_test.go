// SPDX-License-Identifier: MPL-2.0

package ipc

import (
	"context"
	"io"
	"log/slog"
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
	payload, err := proto.Marshal(&ipcpb.Envelope{Id: id, Kind: &ipcpb.Envelope_Request{Request: req}})
	if err != nil {
		c.t.Fatal(err)
	}
	if err := WriteFrame(c.toCore, payload); err != nil {
		c.t.Fatal(err)
	}
	frame, err := ReadFrame(c.fromUI)
	if err != nil {
		c.t.Fatal(err)
	}
	env := &ipcpb.Envelope{}
	if err := proto.Unmarshal(frame, env); err != nil {
		c.t.Fatal(err)
	}
	if env.GetId() != id {
		c.t.Fatalf("response id %d, want %d", env.GetId(), id)
	}
	return env.GetResponse()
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
