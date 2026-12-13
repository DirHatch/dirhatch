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
	"github.com/DirHatch/dirhatch/core/internal/testsshd"
)

// asyncClient reads messages in the background, so requests can be written
// at any time.
type asyncClient struct {
	t        *testing.T
	toCore   *io.PipeWriter
	messages chan *ipcpb.Envelope
}

func startAsync(t *testing.T) *asyncClient {
	t.Helper()
	inR, inW := io.Pipe()
	outR, outW := io.Pipe()
	srv := NewServer(inR, outW, slog.New(slog.DiscardHandler), "build-1", "1.2.3")
	go func() {
		srv.Serve(context.Background())
		outW.Close()
	}()
	c := &asyncClient{t: t, toCore: inW, messages: make(chan *ipcpb.Envelope, 100)}
	go func() {
		defer close(c.messages)
		for {
			frame, err := ReadFrame(outR)
			if err != nil {
				return
			}
			env := &ipcpb.Envelope{}
			if proto.Unmarshal(frame, env) == nil {
				c.messages <- env
			}
		}
	}()
	t.Cleanup(func() { inW.Close() })
	c.send(&ipcpb.Envelope{Id: 1, Kind: &ipcpb.Envelope_Request{Request: hello("build-1")}})
	c.next()
	return c
}

func (c *asyncClient) send(env *ipcpb.Envelope) {
	c.t.Helper()
	payload, _ := proto.Marshal(env)
	if err := WriteFrame(c.toCore, payload); err != nil {
		c.t.Fatal(err)
	}
}

func (c *asyncClient) request(id uint64, req *ipcpb.Request) {
	c.send(&ipcpb.Envelope{Id: id, Kind: &ipcpb.Envelope_Request{Request: req}})
}

func (c *asyncClient) next() *ipcpb.Envelope {
	c.t.Helper()
	select {
	case env, ok := <-c.messages:
		if !ok {
			c.t.Fatal("core stopped")
		}
		return env
	case <-time.After(20 * time.Second):
		c.t.Fatal("no message from the core")
		return nil
	}
}

// response skips messages for other requests (acks) until id's response.
func (c *asyncClient) response(id uint64) (*ipcpb.Response, []*ipcpb.Event) {
	c.t.Helper()
	var events []*ipcpb.Event
	for {
		env := c.next()
		if env.GetId() != id {
			continue
		}
		if env.GetEvent() != nil {
			events = append(events, env.GetEvent())
			continue
		}
		return env.GetResponse(), events
	}
}

func useHome(t *testing.T, server *testsshd.Server) string {
	t.Helper()
	home := t.TempDir()
	t.Setenv("HOME", home)
	t.Setenv("USERPROFILE", home)
	os.MkdirAll(filepath.Join(home, ".ssh"), 0o700)
	config := fmt.Sprintf("Host test\n  HostName 127.0.0.1\n  Port %d\n  User alice\n  IdentityAgent none\n  IdentitiesOnly yes\n", server.Port())
	os.WriteFile(filepath.Join(home, ".ssh", "config"), []byte(config), 0o600)
	return home
}

func TestConnectListDisconnect(t *testing.T) {
	root := t.TempDir()
	os.WriteFile(filepath.Join(root, "hello.txt"), []byte("hi"), 0o644)
	server, err := testsshd.Start(testsshd.Options{User: "alice", Password: "secret", Root: root})
	if err != nil {
		t.Fatal(err)
	}
	defer server.Close()
	useHome(t, server)
	c := startAsync(t)

	list := &ipcpb.Request{Body: &ipcpb.Request_ListSshHosts{ListSshHosts: &ipcpb.ListSshHostsRequest{}}}
	c.request(2, list)
	if resp, _ := c.response(2); fmt.Sprint(resp.GetListSshHosts().GetHosts()) != "[test]" {
		t.Fatalf("hosts: %v", resp)
	}

	c.request(3, &ipcpb.Request{Body: &ipcpb.Request_Connect{Connect: &ipcpb.ConnectRequest{Destination: "test"}}})
	answers := map[ipcpb.ConnectPrompt_Kind]string{
		ipcpb.ConnectPrompt_KIND_HOST_KEY: "yes",
		ipcpb.ConnectPrompt_KIND_PASSWORD: "secret",
	}
	answerID := uint64(100)
	var connected *ipcpb.ConnectResponse
	for connected == nil {
		env := c.next()
		if env.GetId() != 3 {
			continue
		}
		if prompt := env.GetEvent().GetConnectPrompt(); prompt != nil {
			answer, ok := answers[prompt.GetKind()]
			if !ok {
				t.Fatalf("unexpected prompt %v", prompt)
			}
			answerID++
			c.request(answerID, &ipcpb.Request{Body: &ipcpb.Request_ConnectAnswer{ConnectAnswer: &ipcpb.ConnectAnswerRequest{
				ConnectId: 3, PromptId: prompt.GetPromptId(), Answer: answer,
			}}})
			continue
		}
		if connected = env.GetResponse().GetConnect(); connected == nil {
			t.Fatalf("connect failed: %v", env.GetResponse())
		}
	}
	if connected.GetConnectionId() != 3 || connected.GetLabel() != fmt.Sprintf("alice@test:%d", server.Port()) {
		t.Fatalf("connected: %v", connected)
	}

	listDir := func(id uint64) *ipcpb.Response {
		c.request(id, &ipcpb.Request{Body: &ipcpb.Request_ListDir{ListDir: &ipcpb.ListDirRequest{
			Path: connected.GetHome(), ConnectionId: 3,
		}}})
		resp, _ := c.response(id)
		return resp
	}
	if resp := listDir(4); resp.GetListDir().GetCount() != 1 {
		t.Fatalf("list: %v", resp)
	}

	c.request(5, &ipcpb.Request{Body: &ipcpb.Request_Disconnect{Disconnect: &ipcpb.DisconnectRequest{ConnectionId: 3}}})
	if resp, _ := c.response(5); resp.GetAck() == nil {
		t.Fatalf("disconnect: %v", resp)
	}
	if resp := listDir(6); resp.GetError().GetCode() != CodeNotConnected {
		t.Fatalf("list after disconnect: %v", resp)
	}
}

func TestCancelConnectWhileAsking(t *testing.T) {
	server, err := testsshd.Start(testsshd.Options{User: "alice", Password: "secret"})
	if err != nil {
		t.Fatal(err)
	}
	defer server.Close()
	useHome(t, server)
	c := startAsync(t)

	c.request(2, &ipcpb.Request{Body: &ipcpb.Request_Connect{Connect: &ipcpb.ConnectRequest{Destination: "test"}}})
	if env := c.next(); env.GetEvent().GetConnectPrompt() == nil {
		t.Fatalf("expected a prompt, got %v", env)
	}
	c.send(&ipcpb.Envelope{Id: 2, Kind: &ipcpb.Envelope_Cancel{Cancel: &ipcpb.Cancel{}}})
	if resp, _ := c.response(2); resp.GetError().GetCode() != "cancelled" {
		t.Fatalf("response %v", resp)
	}
}
