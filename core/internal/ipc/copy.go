// SPDX-License-Identifier: MPL-2.0

package ipc

import (
	"context"
	"errors"
	"fmt"
	"os"
	"path/filepath"

	"github.com/DirHatch/dirhatch/core/internal/ipcpb"
	"github.com/DirHatch/dirhatch/core/internal/localfs"
	"github.com/DirHatch/dirhatch/core/internal/remote"
	"github.com/DirHatch/dirhatch/core/internal/transfer"
	"github.com/DirHatch/dirhatch/core/internal/vfs"
)

// location returns the file system of a connection (0: the local disk) and
// p as an absolute path on it.
func (s *Server) location(id uint64, p string) (vfs.FS, *remote.Connection, string, error) {
	if id == 0 {
		abs, err := filepath.Abs(p)
		return vfs.Local{}, nil, abs, err
	}
	conn, err := s.connection(id)
	if err != nil {
		return nil, nil, "", err
	}
	return conn.FS(), conn, conn.Resolve(p, ""), nil
}

func (s *Server) copyFiles(ctx context.Context, id uint64, req *ipcpb.CopyRequest,
	emit func(*ipcpb.Event)) *ipcpb.Response {
	src, srcConn, srcDir, err := s.location(req.GetSrcConnectionId(), req.GetSrcDir())
	if err != nil {
		return remoteError(err)
	}
	dst, dstConn, dest, err := s.location(req.GetDstConnectionId(), req.GetDest())
	if err != nil {
		return remoteError(err)
	}
	if req.GetDirect() {
		if srcConn == nil || dstConn == nil || req.GetSrcConnectionId() == req.GetDstConnectionId() {
			return errorResponse(remote.CodeDirectFailed, "a direct copy needs two different servers")
		}
		return s.runJob(ctx, id, emit, []*remote.Connection{srcConn, dstConn},
			func(opts transfer.Options) (transfer.Result, error) {
				return srcConn.DirectCopy(ctx, dstConn, remote.DirectOptions{
					SrcDir: srcDir, Names: req.GetNames(), Dest: dest, Move: req.GetMove(),
					Ask: opts.Ask, Progress: opts.Progress,
				})
			})
	}
	return s.runJob(ctx, id, emit, []*remote.Connection{srcConn, dstConn},
		func(opts transfer.Options) (transfer.Result, error) {
			opts.Src, opts.SrcDir, opts.Names = src, srcDir, req.GetNames()
			opts.Dst, opts.Dest, opts.Move = dst, dest, req.GetMove()
			opts.SameFS = req.GetSrcConnectionId() == req.GetDstConnectionId()
			opts.SrcGuard, opts.DstGuard = guard(src, srcConn), guard(dst, dstConn)
			if opts.SameFS {
				// One question per folder.
				opts.DstGuard = opts.SrcGuard
			}
			if srcConn == nil {
				tree, done := vfs.NewTree(srcDir)
				defer done()
				opts.Src = tree
			}
			if dstConn == nil {
				tree, done := vfs.NewTree(startFolder(dest))
				defer done()
				opts.Dst = tree
			}
			// Both sides on one server: it copies the data itself.
			if opts.SameFS && srcConn != nil {
				if copier := srcConn.ServerCopier(); copier != nil {
					defer copier.Close()
					opts.Copier = copier
				}
			}
			return transfer.Run(ctx, opts)
		})
}

// startFolder returns the local folder that a copy to dest starts in: dest
// if it is a folder, or else the folder that dest is in.
func startFolder(dest string) string {
	if info, err := os.Stat(dest); err == nil && info.IsDir() {
		return dest
	}
	return filepath.Dir(dest)
}

// guard checks the folders that a root panel works in (nil elsewhere).
func guard(fsys vfs.FS, conn *remote.Connection) *vfs.Guard {
	if conn == nil || !conn.IsLend() {
		return nil
	}
	g := vfs.NewGuard(fsys, conn.Trusted()...)
	g.TrustGroups(conn.TrustedGroups()...)
	return g
}

func (s *Server) deleteFiles(ctx context.Context, id uint64, req *ipcpb.DeleteRequest,
	emit func(*ipcpb.Event)) *ipcpb.Response {
	fsys, conn, dir, err := s.location(req.GetConnectionId(), req.GetDir())
	if err != nil {
		return remoteError(err)
	}
	return s.runJob(ctx, id, emit, []*remote.Connection{conn},
		func(opts transfer.Options) (transfer.Result, error) {
			opts.Src, opts.SrcDir, opts.Names = fsys, dir, req.GetNames()
			opts.SrcGuard = guard(fsys, conn)
			if conn == nil {
				tree, done := vfs.NewTree(dir)
				defer done()
				opts.Src = tree
			}
			return transfer.Remove(ctx, opts)
		})
}

func (s *Server) makeDir(req *ipcpb.MakeDirRequest) *ipcpb.Response {
	fsys, conn, p, err := s.location(req.GetConnectionId(), req.GetPath())
	if err != nil {
		return remoteError(err)
	}
	if err := transfer.MakeDir(fsys, p); err != nil {
		if conn != nil && conn.Lost() {
			return errorResponse(remote.CodeConnectionLost,
				fmt.Sprintf("the connection to %s was lost", conn.Target.Label()))
		}
		return jobError(err)
	}
	return ack()
}

// runJob runs a copy or delete with questions, pausing, and progress
// events wired to the UI. conns are the connections it uses (nil for the
// local disk).
func (s *Server) runJob(ctx context.Context, id uint64, emit func(*ipcpb.Event),
	conns []*remote.Connection, run func(transfer.Options) (transfer.Result, error)) *ipcpb.Response {
	lost := func() error {
		for _, c := range conns {
			if c != nil && c.Lost() {
				return &transfer.Error{Code: remote.CodeConnectionLost,
					Err: fmt.Errorf("the connection to %s was lost", c.Target.Label())}
			}
		}
		return nil
	}

	gate := &transfer.Gate{}
	s.mu.Lock()
	s.copyGates[id] = gate
	s.mu.Unlock()
	defer func() {
		s.mu.Lock()
		delete(s.copyGates, id)
		s.mu.Unlock()
	}()

	var nextQuestion uint32
	ask := func(ctx context.Context, q transfer.Question) (transfer.Answer, error) {
		// Retrying cannot bring back a lost connection.
		if err := lost(); err != nil {
			return transfer.Answer{}, err
		}
		nextQuestion++
		key := promptKey{id, nextQuestion}
		answers := make(chan *ipcpb.CopyAnswerRequest, 1)
		s.mu.Lock()
		s.copyAnswers[key] = answers
		s.mu.Unlock()
		defer func() {
			s.mu.Lock()
			delete(s.copyAnswers, key)
			s.mu.Unlock()
		}()

		question := &ipcpb.CopyQuestion{QuestionId: key.promptID, Src: q.Src, Dst: q.Dst,
			Direct: q.Direct, OverwriteOnly: q.OverwriteOnly}
		switch q.Kind {
		case transfer.Exists:
			question.Kind = ipcpb.CopyQuestion_KIND_EXISTS
			question.SrcSize, question.SrcModifiedUnixMs = q.SrcInfo.Size(), q.SrcInfo.ModTime().UnixMilli()
			question.DstSize, question.DstModifiedUnixMs = q.DstInfo.Size(), q.DstInfo.ModTime().UnixMilli()
		case transfer.Failed:
			question.Kind = ipcpb.CopyQuestion_KIND_FAILED
			question.Error = q.Err.Error()
		case transfer.Unsafe:
			question.Kind = ipcpb.CopyQuestion_KIND_UNSAFE
			question.Error = q.Err.Error()
		}
		emit(&ipcpb.Event{Body: &ipcpb.Event_CopyQuestion{CopyQuestion: question}})
		select {
		case a := <-answers:
			return copyAnswer(a)
		case <-ctx.Done():
			return transfer.Answer{}, transfer.ErrCancelled
		}
	}

	result, err := run(transfer.Options{
		Ask:   ask,
		Pause: gate,
		Progress: func(p transfer.Progress) {
			emit(&ipcpb.Event{Body: &ipcpb.Event_CopyProgress{CopyProgress: &ipcpb.CopyProgress{
				Scanning:   p.Scanning,
				FilesTotal: p.FilesTotal,
				BytesTotal: p.BytesTotal,
				FilesDone:  p.FilesDone,
				BytesDone:  p.BytesDone,
				Current:    p.Current,
				Direct:     p.Direct,
				Method:     p.Method,
				OnServer:   p.OnServer,
			}}})
		},
	})
	if err != nil {
		var te *transfer.Error
		if lostErr := lost(); lostErr != nil && !(errors.As(err, &te) && te.Code == transfer.CodeCancelled) {
			err = lostErr
		}
		return jobError(err)
	}
	return &ipcpb.Response{Body: &ipcpb.Response_Copy{Copy: &ipcpb.CopyResponse{
		Files:   result.Files,
		Bytes:   result.Bytes,
		Skipped: result.Skipped,
		Errors:  result.Errors,
	}}}
}

func jobError(err error) *ipcpb.Response {
	var te *transfer.Error
	if errors.As(err, &te) {
		code := te.Code
		if code == transfer.CodeCancelled {
			code = localfs.CodeCancelled
		}
		return errorResponse(code, err.Error())
	}
	return errorResponse(transfer.CodeFailed, err.Error())
}

func copyAnswer(a *ipcpb.CopyAnswerRequest) (transfer.Answer, error) {
	answer := transfer.Answer{NewName: a.GetNewName(), All: a.GetAll()}
	switch a.GetAction() {
	case ipcpb.CopyAnswerRequest_ACTION_SKIP:
		answer.Action = transfer.Skip
	case ipcpb.CopyAnswerRequest_ACTION_OVERWRITE:
		answer.Action = transfer.Overwrite
	case ipcpb.CopyAnswerRequest_ACTION_OVERWRITE_IF_NEWER:
		answer.Action = transfer.OverwriteIfNewer
	case ipcpb.CopyAnswerRequest_ACTION_RENAME:
		answer.Action = transfer.Rename
	case ipcpb.CopyAnswerRequest_ACTION_RETRY:
		answer.Action = transfer.Retry
	case ipcpb.CopyAnswerRequest_ACTION_CONTINUE:
		answer.Action = transfer.Continue
	default:
		return transfer.Answer{}, transfer.ErrCancelled
	}
	return answer, nil
}

// copyAnswerRequest runs in the read loop: the copy is waiting.
func (s *Server) copyAnswerRequest(req *ipcpb.CopyAnswerRequest) *ipcpb.Response {
	s.mu.Lock()
	answers := s.copyAnswers[promptKey{req.GetCopyId(), req.GetQuestionId()}]
	s.mu.Unlock()
	if answers == nil {
		return errorResponse(localfs.CodeNotFound, "no such question")
	}
	select {
	case answers <- req:
	default:
	}
	return ack()
}

func (s *Server) copyPause(req *ipcpb.CopyPauseRequest) *ipcpb.Response {
	s.mu.Lock()
	gate := s.copyGates[req.GetCopyId()]
	s.mu.Unlock()
	if gate == nil {
		return errorResponse(localfs.CodeNotFound, fmt.Sprintf("copy %d is not running", req.GetCopyId()))
	}
	gate.SetPaused(req.GetPaused())
	return ack()
}
