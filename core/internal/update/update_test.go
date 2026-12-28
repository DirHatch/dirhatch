// SPDX-License-Identifier: MPL-2.0

package update

import (
	"context"
	"fmt"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

func serve(t *testing.T, status int, body string) *Checker {
	t.Helper()
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if got := r.Header.Get("User-Agent"); !strings.HasPrefix(got, "DirHatch/") {
			t.Errorf("User-Agent %q", got)
		}
		w.WriteHeader(status)
		_, _ = w.Write([]byte(body))
	}))
	t.Cleanup(srv.Close)
	return NewCheckerFor(srv.URL)
}

func TestNewer(t *testing.T) {
	const alphas = `[
		{"tag_name": "v0.3.0-alpha.1", "prerelease": true, "body": "## New"},
		{"tag_name": "v0.2.0-alpha.1", "prerelease": true}]`
	const mixed = `[
		{"tag_name": "v1.0.1", "body": "fix for the old version"},
		{"tag_name": "v1.2.0-rc.1", "prerelease": true},
		{"tag_name": "v1.1.0"},
		{"tag_name": "v1.0.0"}]`
	tests := []struct {
		name, list, current, want string
	}{
		{"newer pre-release", alphas, "0.2.0-alpha.1", "0.3.0-alpha.1"},
		{"same", alphas, "0.3.0-alpha.1", ""},
		{"same with build ID", alphas, "0.3.0-alpha.1+abc1234", ""},
		{"not released yet", alphas, "0.4.0-alpha.1", ""},
		{"stable has no newer stable", alphas, "0.2.0", ""},
		{"stable skips pre-releases", mixed, "1.0.0", "1.1.0"},
		{"pre-release gets pre-releases", mixed, "1.1.0-beta.1", "1.2.0-rc.1"},
		{"release candidate to stable", `[{"tag_name": "v1.0.0"}]`, "1.0.0-rc.2", "1.0.0"},
		{"numbers, not text", `[{"tag_name": "v0.3.0-alpha.10"}]`, "0.3.0-alpha.9", "0.3.0-alpha.10"},
		{"marked as pre-release only on GitHub", `[{"tag_name": "v1.1.0", "prerelease": true}]`, "1.0.0", ""},
		{"draft", `[{"tag_name": "v9.0.0", "draft": true}]`, "1.0.0", ""},
		{"tags that are no version", `[{"tag_name": "nightly"}, {"tag_name": "v9/../../x"}, {"tag_name": ""}]`, "1.0.0", ""},
		{"no releases", `[]`, "1.0.0", ""},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			got, err := serve(t, http.StatusOK, tt.list).Newer(context.Background(), tt.current)
			if err != nil {
				t.Fatal(err)
			}
			version := ""
			if got != nil {
				version = got.Version
				if want := "https://github.com/DirHatch/dirhatch/releases/tag/v" + version; got.URL != want {
					t.Errorf("URL %q, want %q", got.URL, want)
				}
			}
			if version != tt.want {
				t.Errorf("got %q, want %q", version, tt.want)
			}
		})
	}
}

// servePages serves the pages at ?page=1, 2, and so on, linked like GitHub's.
func servePages(t *testing.T, pages ...string) *Checker {
	t.Helper()
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		page := 1
		_, _ = fmt.Sscan(r.URL.Query().Get("page"), &page)
		if page > len(pages) {
			w.WriteHeader(http.StatusBadGateway)
			return
		}
		if page < len(pages) || pages[page-1] == "" {
			w.Header().Set("Link", fmt.Sprintf(
				`<http://%[1]s/?page=1>; rel="first", <http://%[1]s/?page=%[2]d>; rel="next", <http://%[1]s/?page=%[3]d>; rel="last"`,
				r.Host, page+1, len(pages)))
		}
		_, _ = w.Write([]byte("[" + pages[page-1] + "]"))
	}))
	t.Cleanup(srv.Close)
	return NewCheckerFor(srv.URL)
}

func TestNewerReadsAllPages(t *testing.T) {
	var alphas []string
	for i := 30; i > 0; i-- {
		alphas = append(alphas, fmt.Sprintf(`{"tag_name": "v2.0.0-alpha.%d", "prerelease": true}`, i))
	}
	c := servePages(t, strings.Join(alphas, ","),
		`{"tag_name": "v1.1.1"}, {"tag_name": "v1.2.0"}`, `{"tag_name": "v1.1.0"}`)
	for current, want := range map[string]string{"1.0.0": "1.2.0", "1.0.0-rc.1": "2.0.0-alpha.30"} {
		got, err := c.Newer(context.Background(), current)
		if err != nil || got == nil || got.Version != want {
			t.Errorf("%s: got %+v, %v, want %s", current, got, err, want)
		}
	}
}

func TestNewerFailsWithoutAllPages(t *testing.T) {
	// The empty page links to one that fails.
	got, err := servePages(t, `{"tag_name": "v1.1.0"}`, "").Newer(context.Background(), "1.0.0")
	if err == nil {
		t.Errorf("got %+v, want an error", got)
	}
}

func TestNewerStaysOnTheServer(t *testing.T) {
	other := httptest.NewServer(http.HandlerFunc(func(http.ResponseWriter, *http.Request) {
		t.Error("asked another server")
	}))
	defer other.Close()
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
		w.Header().Set("Link", "<"+other.URL+`>; rel="next"`)
		_, _ = w.Write([]byte("[]"))
	}))
	defer srv.Close()
	if _, err := NewCheckerFor(srv.URL).Newer(context.Background(), "1.0.0"); err == nil {
		t.Error("no error")
	}
}

func TestNewerStopsReading(t *testing.T) {
	requests := 0
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
		requests++
		w.Header().Set("Link", `</>; rel="next"`)
		_, _ = w.Write([]byte(`[{"tag_name": "v1.1.0"}]`))
	}))
	defer srv.Close()
	got, err := NewCheckerFor(srv.URL).Newer(context.Background(), "1.0.0")
	if err != nil || got == nil || requests != maxPages {
		t.Errorf("got %+v, %v after %d requests", got, err, requests)
	}
}

func TestNewerNotes(t *testing.T) {
	c := serve(t, http.StatusOK, `[{"tag_name": "v1.1.0", "body": "## New\n- **Fast**"}]`)
	got, err := c.Newer(context.Background(), "1.0.0")
	if err != nil || got == nil || got.Notes != "## New\n- **Fast**" {
		t.Fatalf("got %+v, %v", got, err)
	}
}

func TestNewerFails(t *testing.T) {
	tests := []struct {
		name    string
		checker *Checker
		current string
	}{
		{"rate limit", serve(t, http.StatusForbidden, `{"message": "API rate limit exceeded"}`), "1.0.0"},
		{"not JSON", serve(t, http.StatusOK, `<html>Sign in to this Wi-Fi</html>`), "1.0.0"},
		{"too large", serve(t, http.StatusOK, "["+strings.Repeat(" ", maxResponse)+"]"), "1.0.0"},
		{"own version", serve(t, http.StatusOK, `[]`), "dev"},
		{"no server", NewCheckerFor("http://127.0.0.1:1"), "1.0.0"},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			if got, err := tt.checker.Newer(context.Background(), tt.current); err == nil {
				t.Errorf("got %+v, want an error", got)
			}
		})
	}
}
