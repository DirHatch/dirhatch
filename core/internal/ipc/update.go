// SPDX-License-Identifier: MPL-2.0

package ipc

import (
	"context"

	"github.com/DirHatch/dirhatch/core/internal/ipcpb"
)

// CodeUpdateCheckFailed means that it is not known whether there is a newer
// version.
const CodeUpdateCheckFailed = "update_check_failed"

func (s *Server) checkUpdate(ctx context.Context) *ipcpb.Response {
	release, err := s.updates.Newer(ctx, s.version)
	if err != nil {
		return errorResponse(CodeUpdateCheckFailed, err.Error())
	}
	found := &ipcpb.CheckUpdateResponse{}
	if release != nil {
		found.Version = release.Version
		found.Url = release.URL
		found.Notes = release.Notes
	}
	return &ipcpb.Response{Body: &ipcpb.Response_CheckUpdate{CheckUpdate: found}}
}
