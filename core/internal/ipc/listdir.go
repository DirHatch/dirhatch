// SPDX-License-Identifier: MPL-2.0

package ipc

import (
	"context"
	"errors"

	"github.com/DirHatch/dirhatch/core/internal/ipcpb"
	"github.com/DirHatch/dirhatch/core/internal/localfs"
	"github.com/DirHatch/dirhatch/core/internal/remote"
)

func (s *Server) listDir(ctx context.Context, req *ipcpb.ListDirRequest, emit func(*ipcpb.Event)) *ipcpb.Response {
	type lister func(ctx context.Context, dir string, opts localfs.ListOptions,
		started func() error, page func([]localfs.Entry) error) (int, error)
	var (
		dir       string
		hasParent bool
		list      lister
	)
	if req.GetConnectionId() == 0 {
		var err error
		if dir, err = localfs.Resolve(req.GetPath(), req.GetChild()); err != nil {
			return listError(err)
		}
		hasParent = localfs.HasParent(dir)
		list = localfs.List
	} else {
		conn, err := s.connection(req.GetConnectionId())
		if err != nil {
			return remoteError(err)
		}
		dir = conn.Resolve(req.GetPath(), req.GetChild())
		hasParent = remote.HasParent(dir)
		list = conn.List
	}

	count, err := list(ctx, dir, localfs.DefaultListOptions,
		func() error {
			emit(&ipcpb.Event{Body: &ipcpb.Event_ListDirStarted{ListDirStarted: &ipcpb.ListDirStarted{
				Path:      dir,
				HasParent: hasParent,
			}}})
			return nil
		},
		func(entries []localfs.Entry) error {
			page := &ipcpb.ListDirPage{Entries: make([]*ipcpb.DirEntry, len(entries))}
			for i, e := range entries {
				page.Entries[i] = &ipcpb.DirEntry{
					Name:           e.Name,
					Type:           entryType(e.Type),
					TargetType:     entryType(e.TargetType),
					Size:           uint64(max(e.Size, 0)),
					ModifiedUnixMs: e.ModUnixMs,
					Permissions:    e.Permissions,
				}
			}
			emit(&ipcpb.Event{Body: &ipcpb.Event_ListDirPage{ListDirPage: page}})
			return nil
		})
	if err != nil {
		return remoteError(err)
	}
	return &ipcpb.Response{Body: &ipcpb.Response_ListDir{ListDir: &ipcpb.ListDirResponse{Count: uint64(count)}}}
}

func listError(err error) *ipcpb.Response {
	var le *localfs.Error
	if errors.As(err, &le) {
		return errorResponse(le.Code, err.Error())
	}
	return errorResponse(localfs.CodeIO, err.Error())
}

func entryType(t localfs.EntryType) ipcpb.DirEntry_Type {
	switch t {
	case localfs.TypeFile:
		return ipcpb.DirEntry_TYPE_FILE
	case localfs.TypeDirectory:
		return ipcpb.DirEntry_TYPE_DIRECTORY
	case localfs.TypeSymlink:
		return ipcpb.DirEntry_TYPE_SYMLINK
	case localfs.TypeOther:
		return ipcpb.DirEntry_TYPE_OTHER
	default:
		return ipcpb.DirEntry_TYPE_UNSPECIFIED
	}
}
