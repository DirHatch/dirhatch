// SPDX-License-Identifier: MPL-2.0

package ipc

import (
	"context"
	"errors"
	"fmt"
	"os"

	"github.com/DirHatch/dirhatch/core/internal/ipcpb"
	"github.com/DirHatch/dirhatch/core/internal/localfs"
	"github.com/DirHatch/dirhatch/core/internal/remote"
)

// CodeNotConnected is returned for a connection that is closed or unknown.
const CodeNotConnected = "not_connected"

type promptKey struct {
	connectID uint64
	promptID  uint32
}

type promptAnswer struct {
	text   string
	cancel bool
}

func sshConfig() *remote.Config {
	home, _ := os.UserHomeDir()
	return remote.NewConfig(home)
}

func (s *Server) connect(ctx context.Context, id uint64, req *ipcpb.ConnectRequest,
	emit func(*ipcpb.Event)) *ipcpb.Response {
	dest, err := remote.ParseDestination(req.GetDestination())
	if err != nil {
		return errorResponse(remote.CodeConnectFailed, err.Error())
	}
	switch req.GetForwardAgent() {
	case ipcpb.ConnectRequest_FORWARD_AGENT_YES:
		dest.ForwardAgent = "yes"
	case ipcpb.ConnectRequest_FORWARD_AGENT_NO:
		dest.ForwardAgent = "no"
	}

	var nextPrompt uint32
	prompter := func(ctx context.Context, p remote.Prompt) (string, error) {
		nextPrompt++
		key := promptKey{id, nextPrompt}
		answers := make(chan promptAnswer, 1)
		s.mu.Lock()
		s.prompts[key] = answers
		s.mu.Unlock()
		defer func() {
			s.mu.Lock()
			delete(s.prompts, key)
			s.mu.Unlock()
		}()

		emit(&ipcpb.Event{Body: &ipcpb.Event_ConnectPrompt{ConnectPrompt: &ipcpb.ConnectPrompt{
			PromptId:    key.promptID,
			Kind:        promptKind(p.Kind),
			Host:        p.Host,
			Message:     p.Message,
			Echo:        p.Echo,
			KeyType:     p.KeyType,
			Fingerprint: p.Fingerprint,
		}}})
		select {
		case a := <-answers:
			if a.cancel {
				return "", remote.ErrCancelled
			}
			return a.text, nil
		case <-ctx.Done():
			return "", remote.ErrCancelled
		}
	}

	conn, err := remote.Connect(ctx, sshConfig(), dest, prompter)
	if err != nil {
		return remoteError(err)
	}
	s.mu.Lock()
	s.connections[id] = conn
	s.mu.Unlock()
	return &ipcpb.Response{Body: &ipcpb.Response_Connect{Connect: &ipcpb.ConnectResponse{
		ConnectionId: id,
		Label:        conn.Target.Label(),
		Home:         conn.Home,
	}}}
}

// lendOpen opens the SFTP server that a root shell in a terminal lends to
// the panels. It becomes a connection with the request's ID.
func (s *Server) lendOpen(ctx context.Context, id uint64, req *ipcpb.LendOpenRequest) *ipcpb.Response {
	l := remote.Lend{Dir: req.GetDir(), Token: req.GetToken(), BaseUID: req.GetBaseUid()}
	var lend *remote.Connection
	if cid := req.GetConnectionId(); cid != 0 {
		conn, err := s.connection(cid)
		if err != nil {
			return remoteError(err)
		}
		if lend, err = conn.OpenLend(ctx, l); err != nil {
			return remoteError(err)
		}
	} else {
		var err error
		if lend, err = remote.OpenLocalLend(ctx, l); err != nil {
			return remoteError(err)
		}
	}
	s.mu.Lock()
	s.connections[id] = lend
	s.mu.Unlock()
	return &ipcpb.Response{Body: &ipcpb.Response_Connect{Connect: &ipcpb.ConnectResponse{
		ConnectionId: id,
		Label:        lend.Target.Label(),
		Home:         lend.Home,
	}}}
}

// connectAnswer runs in the read loop: the connect request is waiting.
func (s *Server) connectAnswer(req *ipcpb.ConnectAnswerRequest) *ipcpb.Response {
	s.mu.Lock()
	answers := s.prompts[promptKey{req.GetConnectId(), req.GetPromptId()}]
	s.mu.Unlock()
	if answers == nil {
		return errorResponse(localfs.CodeNotFound, "no such question")
	}
	select {
	case answers <- promptAnswer{text: req.GetAnswer(), cancel: req.GetCancel()}:
	default:
	}
	return ack()
}

func (s *Server) disconnect(req *ipcpb.DisconnectRequest) *ipcpb.Response {
	s.mu.Lock()
	conn := s.connections[req.GetConnectionId()]
	delete(s.connections, req.GetConnectionId())
	s.mu.Unlock()
	if conn == nil {
		return errorResponse(CodeNotConnected, fmt.Sprintf("connection %d is not open", req.GetConnectionId()))
	}
	conn.Close()
	return ack()
}

func (s *Server) connection(id uint64) (*remote.Connection, error) {
	s.mu.Lock()
	conn := s.connections[id]
	s.mu.Unlock()
	if conn == nil {
		return nil, &remote.Error{Code: CodeNotConnected, Err: fmt.Errorf("connection %d is not open", id)}
	}
	if conn.Lost() {
		return nil, &remote.Error{Code: remote.CodeConnectionLost, Err: fmt.Errorf("the connection to %s was lost", conn.Target.Label())}
	}
	return conn, nil
}

func (s *Server) closeConnections() {
	s.mu.Lock()
	conns := s.connections
	s.connections = make(map[uint64]*remote.Connection)
	s.mu.Unlock()
	for _, c := range conns {
		c.Close()
	}
}

func listSSHHosts() *ipcpb.Response {
	return &ipcpb.Response{Body: &ipcpb.Response_ListSshHosts{ListSshHosts: &ipcpb.ListSshHostsResponse{
		Hosts: sshConfig().Hosts(),
	}}}
}

func remoteError(err error) *ipcpb.Response {
	var re *remote.Error
	if errors.As(err, &re) {
		return errorResponse(re.Code, err.Error())
	}
	return listError(err)
}

func promptKind(k remote.PromptKind) ipcpb.ConnectPrompt_Kind {
	switch k {
	case remote.PromptPassword:
		return ipcpb.ConnectPrompt_KIND_PASSWORD
	case remote.PromptPassphrase:
		return ipcpb.ConnectPrompt_KIND_PASSPHRASE
	case remote.PromptKeyboardInteractive:
		return ipcpb.ConnectPrompt_KIND_KEYBOARD_INTERACTIVE
	case remote.PromptHostKey:
		return ipcpb.ConnectPrompt_KIND_HOST_KEY
	case remote.PromptForwardAgent:
		return ipcpb.ConnectPrompt_KIND_FORWARD_AGENT
	case remote.PromptHostKeyChanged:
		return ipcpb.ConnectPrompt_KIND_HOST_KEY_CHANGED
	default:
		return ipcpb.ConnectPrompt_KIND_UNSPECIFIED
	}
}

func ack() *ipcpb.Response {
	return &ipcpb.Response{Body: &ipcpb.Response_Ack{Ack: &ipcpb.Ack{}}}
}
