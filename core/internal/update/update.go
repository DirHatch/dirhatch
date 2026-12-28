// SPDX-License-Identifier: MPL-2.0

// Package update looks for a newer version of DirHatch in the project's
// GitHub releases. It only finds it: the user downloads and installs it.
package update

import (
	"context"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"strings"
	"time"

	"golang.org/x/mod/semver"
)

const (
	// The list, not /releases/latest: that one leaves out pre-releases.
	// Drafts are not in the list, so a release counts once it is published.
	releasesAPI  = "https://api.github.com/repos/DirHatch/dirhatch/releases?per_page=30"
	releasesPage = "https://github.com/DirHatch/dirhatch/releases/tag/"

	timeout = 20 * time.Second
	// 30 releases have less than 1 MB.
	maxResponse = 8 << 20
)

// Release is a published version of DirHatch.
type Release struct {
	Version string // without the "v" of the tag
	URL     string // its page on GitHub
	Notes   string // Markdown
}

// Checker asks GitHub for releases.
type Checker struct {
	url    string
	client *http.Client
}

// NewChecker returns a checker for the releases of DirHatch.
func NewChecker() *Checker {
	return NewCheckerFor(releasesAPI)
}

// NewCheckerFor returns a checker that reads the list from url (for tests).
func NewCheckerFor(url string) *Checker {
	return &Checker{url: url, client: &http.Client{Timeout: timeout}}
}

type githubRelease struct {
	TagName    string `json:"tag_name"`
	Draft      bool   `json:"draft"`
	Prerelease bool   `json:"prerelease"`
	Body       string `json:"body"`
}

// Newer returns the newest release after version current, or nil if there is
// none. A stable version hears only of stable ones; a pre-release (0.4.0-beta.1)
// of all.
//
// GitHub gets nothing but the version, in the User-Agent header.
func (c *Checker) Newer(ctx context.Context, current string) (*Release, error) {
	currentTag := "v" + current
	if !semver.IsValid(currentTag) {
		return nil, fmt.Errorf("this version (%q) is not a semantic version", current)
	}
	releases, err := c.list(ctx, current)
	if err != nil {
		return nil, err
	}
	stableOnly := semver.Prerelease(currentTag) == ""
	newestTag := currentTag
	var newest *Release
	for _, r := range releases {
		// The tag becomes part of a link: a valid version has no special
		// characters.
		if r.Draft || !semver.IsValid(r.TagName) {
			continue
		}
		if stableOnly && (r.Prerelease || semver.Prerelease(r.TagName) != "") {
			continue
		}
		// The list is in order of date. A fix for an old version can come
		// after a newer version.
		if semver.Compare(r.TagName, newestTag) <= 0 {
			continue
		}
		newestTag = r.TagName
		newest = &Release{
			Version: strings.TrimPrefix(r.TagName, "v"),
			URL:     releasesPage + url.PathEscape(r.TagName),
			Notes:   r.Body,
		}
	}
	return newest, nil
}

func (c *Checker) list(ctx context.Context, current string) ([]githubRelease, error) {
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, c.url, nil)
	if err != nil {
		return nil, err
	}
	req.Header.Set("Accept", "application/vnd.github+json")
	req.Header.Set("X-GitHub-Api-Version", "2022-11-28")
	req.Header.Set("User-Agent", "DirHatch/"+current)
	resp, err := c.client.Do(req)
	if err != nil {
		return nil, err
	}
	defer func() { _ = resp.Body.Close() }()
	if resp.StatusCode != http.StatusOK {
		return nil, fmt.Errorf("GitHub answered %s", resp.Status)
	}
	body, err := io.ReadAll(io.LimitReader(resp.Body, maxResponse+1))
	if err != nil {
		return nil, fmt.Errorf("read the list of releases: %w", err)
	}
	if len(body) > maxResponse {
		return nil, fmt.Errorf("the list of releases is larger than %d bytes", maxResponse)
	}
	var releases []githubRelease
	if err := json.Unmarshal(body, &releases); err != nil {
		return nil, fmt.Errorf("read the list of releases: %w", err)
	}
	return releases, nil
}
