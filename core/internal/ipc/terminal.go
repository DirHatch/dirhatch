// SPDX-License-Identifier: MPL-2.0

package ipc

import (
	"context"
	"fmt"
	"sync"

	"github.com/DirHatch/dirhatch/core/internal/ipcpb"
	"github.com/DirHatch/dirhatch/core/internal/localfs"
	"github.com/DirHatch/dirhatch/core/internal/remote"
	"github.com/DirHatch/dirhatch/core/internal/terminal"
)

// CodeTerminalStartFailed is returned when the shell cannot be started.
const CodeTerminalStartFailed = "terminal_start_failed"

func (s *Server) terminalOpen(ctx context.Context, id uint64, req *ipcpb.TerminalOpenRequest,
	emit func(*ipcpb.Event)) *ipcpb.Response {
	var session terminal.Shell
	var conn *remote.Connection
	var sshToken string // local shells only
	token := terminal.NewToken()
	if id := req.GetConnectionId(); id != 0 {
		var err error
		if conn, err = s.connection(id); err != nil {
			return remoteError(err)
		}
		shell, err := conn.OpenTerminal(ctx, remote.TerminalOptions{
			Dir:         req.GetCwd(),
			Cols:        int(req.GetCols()),
			Rows:        int(req.GetRows()),
			Integration: true,
			Version:     s.version,
			Token:       token,
		})
		if err != nil {
			return remoteError(err)
		}
		session = shell
	} else {
		sshToken = terminal.NewToken()
		local, err := terminal.Start(terminal.Options{
			Dir:  req.GetCwd(),
			Env:  terminal.Environment(s.version, sshToken, token),
			Cols: int(req.GetCols()),
			Rows: int(req.GetRows()),

			ShellIntegration: true,
		})
		if err != nil {
			return errorResponse(CodeTerminalStartFailed, err.Error())
		}
		session = local
	}

	s.mu.Lock()
	s.terminals[id] = session
	s.mu.Unlock()
	defer func() {
		s.mu.Lock()
		delete(s.terminals, id)
		s.mu.Unlock()
	}()

	emit(&ipcpb.Event{Body: &ipcpb.Event_TerminalStarted{TerminalStarted: &ipcpb.TerminalStarted{
		Shell:             session.Program(),
		IntegrationScript: session.IntegrationScript(),
		SshToken:          sshToken,
		Token:             token,
	}}})

	// Output read after Run returns must not follow the response.
	var outMu sync.Mutex
	finished := false
	code := session.Run(ctx, func(data []byte) {
		outMu.Lock()
		defer outMu.Unlock()
		if !finished {
			emit(&ipcpb.Event{Body: &ipcpb.Event_TerminalOutput{TerminalOutput: &ipcpb.TerminalOutput{Data: data}}})
		}
	})
	outMu.Lock()
	finished = true
	outMu.Unlock()

	if conn != nil && conn.Lost() && ctx.Err() == nil {
		return errorResponse(remote.CodeConnectionLost,
			fmt.Sprintf("the connection to %s was lost", conn.Target.Label()))
	}

	return &ipcpb.Response{Body: &ipcpb.Response_TerminalExited{TerminalExited: &ipcpb.TerminalExited{
		ExitCode: int32(code),
	}}}
}

func (s *Server) terminalSession(id uint64) (terminal.Shell, *ipcpb.Response) {
	s.mu.Lock()
	session := s.terminals[id]
	s.mu.Unlock()
	if session == nil {
		return nil, errorResponse(localfs.CodeNotFound, fmt.Sprintf("terminal %d is not running", id))
	}
	return session, nil
}

func (s *Server) terminalInput(req *ipcpb.TerminalInputRequest) *ipcpb.Response {
	session, errResp := s.terminalSession(req.GetTerminalId())
	if errResp != nil {
		return errResp
	}
	session.Write(req.GetData())
	return terminalAck()
}

func (s *Server) terminalResize(req *ipcpb.TerminalResizeRequest) *ipcpb.Response {
	session, errResp := s.terminalSession(req.GetTerminalId())
	if errResp != nil {
		return errResp
	}
	if err := session.Resize(int(req.GetCols()), int(req.GetRows())); err != nil {
		return errorResponse(localfs.CodeIO, err.Error())
	}
	return terminalAck()
}

func terminalAck() *ipcpb.Response {
	return &ipcpb.Response{Body: &ipcpb.Response_TerminalAck{TerminalAck: &ipcpb.TerminalAck{}}}
}
