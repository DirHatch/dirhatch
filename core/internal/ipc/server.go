// SPDX-License-Identifier: MPL-2.0

// Package ipc serves requests from the desktop UI over a pair of streams
// (the core's stdin and stdout).
package ipc

import (
	"context"
	"errors"
	"fmt"
	"io"
	"log/slog"
	"sync"

	"google.golang.org/protobuf/proto"

	"github.com/DirHatch/dirhatch/core/internal/ipcpb"
	"github.com/DirHatch/dirhatch/core/internal/remote"
	"github.com/DirHatch/dirhatch/core/internal/terminal"
	"github.com/DirHatch/dirhatch/core/internal/transfer"
	"github.com/DirHatch/dirhatch/core/internal/update"
)

// Error codes sent in ipcpb.Error.
const (
	CodeBuildMismatch = "build_mismatch"
	CodeHelloRequired = "hello_required"
	CodeDuplicateID   = "duplicate_id"
	CodeUnsupported   = "unsupported"
)

// Server reads requests from in and writes responses to out.
type Server struct {
	in      io.Reader
	out     io.Writer
	log     *slog.Logger
	buildID string
	version string
	updates *update.Checker

	writeMu sync.Mutex

	mu          sync.Mutex
	inflight    map[uint64]context.CancelFunc
	terminals   map[uint64]terminal.Shell
	connections map[uint64]*remote.Connection
	prompts     map[promptKey]chan promptAnswer
	copyAnswers map[promptKey]chan *ipcpb.CopyAnswerRequest
	copyGates   map[uint64]*transfer.Gate
	writeData   map[uint64]chan []byte
	wg          sync.WaitGroup

	// Only used by the read loop goroutine.
	helloDone bool
}

// NewServer creates a server for one UI connection.
func NewServer(in io.Reader, out io.Writer, log *slog.Logger, buildID, version string) *Server {
	return &Server{
		in:          in,
		out:         out,
		log:         log,
		buildID:     buildID,
		version:     version,
		updates:     update.NewChecker(),
		inflight:    make(map[uint64]context.CancelFunc),
		terminals:   make(map[uint64]terminal.Shell),
		connections: make(map[uint64]*remote.Connection),
		prompts:     make(map[promptKey]chan promptAnswer),
		copyAnswers: make(map[promptKey]chan *ipcpb.CopyAnswerRequest),
		copyGates:   make(map[uint64]*transfer.Gate),
		writeData:   make(map[uint64]chan []byte),
	}
}

// Serve handles messages until the input ends. It returns nil when the UI
// closes the stream, so the core exits when the UI is gone.
func (s *Server) Serve(ctx context.Context) error {
	ctx, cancel := context.WithCancel(ctx)
	defer s.closeConnections()
	defer s.wg.Wait()
	defer cancel()

	for {
		frame, err := ReadFrame(s.in)
		if errors.Is(err, io.EOF) {
			return nil
		}
		if err != nil {
			return fmt.Errorf("read: %w", err)
		}
		env := &ipcpb.Envelope{}
		if err := proto.Unmarshal(frame, env); err != nil {
			return fmt.Errorf("decode: %w", err)
		}
		switch kind := env.GetKind().(type) {
		case *ipcpb.Envelope_Request:
			s.handleRequest(ctx, env.GetId(), kind.Request)
		case *ipcpb.Envelope_Cancel:
			s.cancel(env.GetId())
		default:
			s.log.Warn("ignoring unexpected message", "id", env.GetId())
		}
	}
}

func (s *Server) handleRequest(ctx context.Context, id uint64, req *ipcpb.Request) {
	if hello := req.GetHello(); hello != nil {
		s.reply(id, s.hello(hello))
		return
	}
	if !s.helloDone {
		s.reply(id, errorResponse(CodeHelloRequired, "the first request must be hello"))
		return
	}
	// Quick requests whose order matters run here, in the order they arrive.
	switch body := req.GetBody().(type) {
	case *ipcpb.Request_TerminalInput:
		s.reply(id, s.terminalInput(body.TerminalInput))
		return
	case *ipcpb.Request_TerminalResize:
		s.reply(id, s.terminalResize(body.TerminalResize))
		return
	case *ipcpb.Request_ConnectAnswer:
		s.reply(id, s.connectAnswer(body.ConnectAnswer))
		return
	case *ipcpb.Request_CopyAnswer:
		s.reply(id, s.copyAnswerRequest(body.CopyAnswer))
		return
	case *ipcpb.Request_CopyPause:
		s.reply(id, s.copyPause(body.CopyPause))
		return
	case *ipcpb.Request_FileWriteData:
		s.reply(id, s.fileWriteData(body.FileWriteData))
		return
	}

	reqCtx, cancel := context.WithCancel(ctx)
	s.mu.Lock()
	if _, exists := s.inflight[id]; exists {
		s.mu.Unlock()
		cancel()
		s.reply(id, errorResponse(CodeDuplicateID, fmt.Sprintf("request %d is already running", id)))
		return
	}
	s.inflight[id] = cancel
	s.mu.Unlock()

	s.wg.Add(1)
	go func() {
		defer s.wg.Done()
		resp := s.dispatch(reqCtx, id, req, func(ev *ipcpb.Event) {
			s.send(&ipcpb.Envelope{Id: id, Kind: &ipcpb.Envelope_Event{Event: ev}})
		})
		s.mu.Lock()
		delete(s.inflight, id)
		s.mu.Unlock()
		cancel()
		s.reply(id, resp)
	}()
}

func (s *Server) hello(req *ipcpb.HelloRequest) *ipcpb.Response {
	if req.GetBuildId() != s.buildID {
		return errorResponse(CodeBuildMismatch,
			fmt.Sprintf("UI build %q does not match core build %q", req.GetBuildId(), s.buildID))
	}
	s.helloDone = true
	return &ipcpb.Response{Body: &ipcpb.Response_Hello{Hello: &ipcpb.HelloResponse{
		BuildId: s.buildID,
		Version: s.version,
	}}}
}

// dispatch runs one request. Handlers may send events with emit before
// they return the response. Long-running handlers must stop when ctx is
// cancelled.
func (s *Server) dispatch(ctx context.Context, id uint64, req *ipcpb.Request, emit func(*ipcpb.Event)) *ipcpb.Response {
	switch body := req.GetBody().(type) {
	case *ipcpb.Request_Ping:
		return &ipcpb.Response{Body: &ipcpb.Response_Ping{Ping: &ipcpb.PingResponse{}}}
	case *ipcpb.Request_ListDir:
		return s.listDir(ctx, body.ListDir, emit)
	case *ipcpb.Request_Connect:
		return s.connect(ctx, id, body.Connect, emit)
	case *ipcpb.Request_Disconnect:
		return s.disconnect(body.Disconnect)
	case *ipcpb.Request_ListSshHosts:
		return listSSHHosts()
	case *ipcpb.Request_TerminalOpen:
		return s.terminalOpen(ctx, id, body.TerminalOpen, emit)
	case *ipcpb.Request_Copy:
		return s.copyFiles(ctx, id, body.Copy, emit)
	case *ipcpb.Request_DeleteFiles:
		return s.deleteFiles(ctx, id, body.DeleteFiles, emit)
	case *ipcpb.Request_MakeDir:
		return s.makeDir(body.MakeDir)
	case *ipcpb.Request_LendOpen:
		return s.lendOpen(ctx, id, body.LendOpen)
	case *ipcpb.Request_FileRead:
		return s.fileRead(ctx, body.FileRead, emit)
	case *ipcpb.Request_FileWrite:
		return s.fileWrite(ctx, id, body.FileWrite, emit)
	case *ipcpb.Request_Properties:
		return s.properties(ctx, body.Properties)
	case *ipcpb.Request_Measure:
		return s.measure(ctx, body.Measure, emit)
	case *ipcpb.Request_ChangeAttributes:
		return s.changeAttributes(ctx, id, body.ChangeAttributes, emit)
	case *ipcpb.Request_CheckUpdate:
		return s.checkUpdate(ctx)
	default:
		return errorResponse(CodeUnsupported, "unknown request")
	}
}

func (s *Server) cancel(id uint64) {
	s.mu.Lock()
	cancel := s.inflight[id]
	s.mu.Unlock()
	if cancel != nil {
		cancel()
	}
}

func (s *Server) reply(id uint64, resp *ipcpb.Response) {
	s.send(&ipcpb.Envelope{Id: id, Kind: &ipcpb.Envelope_Response{Response: resp}})
}

func (s *Server) send(env *ipcpb.Envelope) {
	payload, err := proto.Marshal(env)
	if err != nil {
		s.log.Error("encode message", "id", env.GetId(), "err", err)
		return
	}
	s.writeMu.Lock()
	defer s.writeMu.Unlock()
	if err := WriteFrame(s.out, payload); err != nil {
		s.log.Error("write message", "id", env.GetId(), "err", err)
	}
}

func errorResponse(code, message string) *ipcpb.Response {
	return &ipcpb.Response{Body: &ipcpb.Response_Error{Error: &ipcpb.Error{Code: code, Message: message}}}
}
