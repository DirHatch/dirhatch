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
	releasesAPI  = "https://api.github.com/repos/DirHatch/dirhatch/releases?per_page=100"
	releasesPage = "https://github.com/DirHatch/dirhatch/releases/tag/"

	// For all pages together.
	timeout = 20 * time.Second
	// For one page. 100 releases have about 3 MB.
	maxResponse = 8 << 20
	// The newest releases come first, so what a longer list has after these is
	// too old to matter.
	maxPages = 10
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
	return &Checker{url: url, client: &http.Client{}}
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

// list reads the releases from all pages. If one page fails, so does the
// whole list: the newest version may be on that page.
func (c *Checker) list(ctx context.Context, current string) ([]githubRelease, error) {
	ctx, cancel := context.WithTimeout(ctx, timeout)
	defer cancel()
	var releases []githubRelease
	next := c.url
	for page := 0; next != "" && page < maxPages; page++ {
		found, following, err := c.page(ctx, next, current)
		if err != nil {
			return nil, err
		}
		releases = append(releases, found...)
		next = following
	}
	return releases, nil
}

// page reads one page of the list. It also returns the address of the next
// one, or "" after the last.
func (c *Checker) page(ctx context.Context, address, current string) ([]githubRelease, string, error) {
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, address, nil)
	if err != nil {
		return nil, "", err
	}
	req.Header.Set("Accept", "application/vnd.github+json")
	req.Header.Set("X-GitHub-Api-Version", "2022-11-28")
	req.Header.Set("User-Agent", "DirHatch/"+current)
	resp, err := c.client.Do(req)
	if err != nil {
		return nil, "", err
	}
	defer func() { _ = resp.Body.Close() }()
	if resp.StatusCode != http.StatusOK {
		return nil, "", fmt.Errorf("GitHub answered %s", resp.Status)
	}
	body, err := io.ReadAll(io.LimitReader(resp.Body, maxResponse+1))
	if err != nil {
		return nil, "", fmt.Errorf("read the list of releases: %w", err)
	}
	if len(body) > maxResponse {
		return nil, "", fmt.Errorf("the list of releases is larger than %d bytes", maxResponse)
	}
	var releases []githubRelease
	if err := json.Unmarshal(body, &releases); err != nil {
		return nil, "", fmt.Errorf("read the list of releases: %w", err)
	}
	next, err := nextPage(req.URL, resp.Header.Values("Link"))
	if err != nil {
		return nil, "", err
	}
	return releases, next, nil
}

// nextPage finds the next page in the Link headers of the page at current:
//
//	<https://api.github.com/…&page=2>; rel="next", <…>; rel="last"
//
// It returns "" if there is none.
func nextPage(current *url.URL, headers []string) (string, error) {
	for _, link := range strings.Split(strings.Join(headers, ","), ",") {
		target, params, _ := strings.Cut(link, ";")
		if !strings.Contains(params, `rel="next"`) {
			continue
		}
		next, err := current.Parse(strings.Trim(target, " <>"))
		if err != nil {
			return "", fmt.Errorf("read the next page of releases: %w", err)
		}
		// Ask nobody but GitHub.
		if next.Scheme != current.Scheme || next.Host != current.Host {
			return "", fmt.Errorf("the next page of releases is on another server (%s)", next.Host)
		}
		return next.String(), nil
	}
	return "", nil
}
