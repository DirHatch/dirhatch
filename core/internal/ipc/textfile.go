// SPDX-License-Identifier: MPL-2.0

package ipc

import (
	"context"
	"errors"
	"fmt"
	"time"

	"github.com/DirHatch/dirhatch/core/internal/ipcpb"
	"github.com/DirHatch/dirhatch/core/internal/localfs"
	"github.com/DirHatch/dirhatch/core/internal/remote"
	"github.com/DirHatch/dirhatch/core/internal/textfile"
	"github.com/DirHatch/dirhatch/core/internal/vfs"
)

func (s *Server) fileRead(ctx context.Context, req *ipcpb.FileReadRequest, emit func(*ipcpb.Event)) *ipcpb.Response {
	fsys, conn, dir, err := s.location(req.GetConnectionId(), req.GetDir())
	if err != nil {
		return remoteError(err)
	}
	path := fsys.Join(dir, req.GetName())
	err = textfile.Read(ctx, fsys, path, textfile.ReadOptions{
		Encoding:    req.GetEncoding(),
		MaxSize:     int64(min(req.GetMaxSize(), 1<<62)),
		AllowBinary: req.GetAllowBinary(),
	}, func(info textfile.Info) error {
		emit(&ipcpb.Event{Body: &ipcpb.Event_FileReadStarted{FileReadStarted: &ipcpb.FileReadStarted{
			Path:           info.Path,
			Size:           uint64(max(info.Size, 0)),
			ModifiedUnixMs: info.ModTime.UnixMilli(),
			Encoding:       info.Encoding,
			Bom:            info.BOM,
			Binary:         info.Binary,
			FileId:         info.FileID,
		}}})
		return nil
	}, func(data []byte) error {
		// emit encodes the event at once, so data may be reused after it.
		emit(&ipcpb.Event{Body: &ipcpb.Event_FileReadPage{FileReadPage: &ipcpb.FileReadPage{Data: data}}})
		return nil
	})
	if err != nil {
		return fileError(conn, err)
	}
	return ack()
}

func (s *Server) fileWrite(ctx context.Context, id uint64, req *ipcpb.FileWriteRequest,
	emit func(*ipcpb.Event)) *ipcpb.Response {
	fsys, conn, path, err := s.location(req.GetConnectionId(), req.GetPath())
	if err != nil {
		return remoteError(err)
	}
	data := make(chan []byte, 1)
	s.mu.Lock()
	s.writeData[id] = data
	s.mu.Unlock()
	defer func() {
		s.mu.Lock()
		delete(s.writeData, id)
		s.mu.Unlock()
	}()

	info, err := textfile.Save(ctx, fsys, path, textfile.SaveOptions{
		Encoding:      req.GetEncoding(),
		BOM:           req.GetBom(),
		Size:          int64(min(req.GetSize(), 1<<62)),
		ExpectSize:    int64(min(req.GetExpectSize(), 1<<62)),
		ExpectModTime: time.UnixMilli(req.GetExpectModifiedUnixMs()),
		ExpectFileID:  req.GetExpectFileId(),
		Overwrite:     req.GetOverwrite(),
		Guard:         guard(fsys, conn),
		AllowUnsafe:   req.GetAllowUnsafeFolder(),
		Create:        req.GetCreate(),
		Next: func(ctx context.Context) ([]byte, error) {
			emit(&ipcpb.Event{Body: &ipcpb.Event_FileWriteNeed{FileWriteNeed: &ipcpb.FileWriteNeed{}}})
			select {
			case d := <-data:
				return d, nil
			case <-ctx.Done():
				return nil, ctx.Err()
			}
		},
	})
	if err != nil {
		return fileError(conn, err)
	}
	return &ipcpb.Response{Body: &ipcpb.Response_FileWrite{FileWrite: &ipcpb.FileWriteResponse{
		Size:           uint64(max(info.Size(), 0)),
		ModifiedUnixMs: info.ModTime().UnixMilli(),
		FileId:         vfs.FileID(info),
	}}}
}

// fileWriteData runs in the read loop: the write is waiting for it.
func (s *Server) fileWriteData(req *ipcpb.FileWriteDataRequest) *ipcpb.Response {
	s.mu.Lock()
	data := s.writeData[req.GetWriteId()]
	s.mu.Unlock()
	if data == nil {
		return errorResponse(localfs.CodeNotFound, fmt.Sprintf("write %d is not running", req.GetWriteId()))
	}
	select {
	case data <- req.GetData():
		return ack()
	default:
		return errorResponse(CodeUnsupported, "text sent before the core asked for it")
	}
}

func fileError(conn *remote.Connection, err error) *ipcpb.Response {
	if conn != nil && conn.Lost() {
		return errorResponse(remote.CodeConnectionLost,
			fmt.Sprintf("the connection to %s was lost", conn.Target.Label()))
	}
	var te *textfile.Error
	if errors.As(err, &te) {
		if te.Code == textfile.CodeUnsafeFolder {
			// The UI shows who can change the folder.
			return errorResponse(te.Code, te.Err.Error())
		}
		return errorResponse(te.Code, err.Error())
	}
	return listError(err)
}
