// SPDX-License-Identifier: MPL-2.0

package ipc

import (
	"context"
	"io"
	"log/slog"
	"net/http"
	"net/http/httptest"
	"testing"

	"github.com/DirHatch/dirhatch/core/internal/update"
)

func TestCheckUpdate(t *testing.T) {
	status := http.StatusOK
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
		w.WriteHeader(status)
		_, _ = w.Write([]byte(`[{"tag_name": "v1.3.0", "body": "notes"}]`))
	}))
	defer srv.Close()
	check := func(version string) (string, string) {
		s := NewServer(nil, io.Discard, slog.New(slog.DiscardHandler), "build-1", version)
		s.updates = update.NewCheckerFor(srv.URL)
		resp := s.checkUpdate(context.Background())
		return resp.GetCheckUpdate().GetVersion(), resp.GetError().GetCode()
	}

	if version, code := check("1.2.3"); version != "1.3.0" || code != "" {
		t.Errorf("got version %q, error %q", version, code)
	}
	if version, code := check("1.3.0"); version != "" || code != "" {
		t.Errorf("newest version: got version %q, error %q", version, code)
	}
	status = http.StatusTooManyRequests
	if version, code := check("1.2.3"); version != "" || code != CodeUpdateCheckFailed {
		t.Errorf("failed check: got version %q, error %q", version, code)
	}
}
