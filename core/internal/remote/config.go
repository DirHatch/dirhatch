// SPDX-License-Identifier: MPL-2.0

// Package remote connects to servers over SSH and reads their folders over
// SFTP. Settings come from the user's ~/.ssh/config and known_hosts, so a
// server works the same way as with the ssh command.
package remote

import (
	"bufio"
	"errors"
	"fmt"
	"net"
	"net/url"
	"os"
	"os/user"
	"path/filepath"
	"runtime"
	"sort"
	"strconv"
	"strings"
	"sync"
	"time"

	sshconfig "github.com/kevinburke/ssh_config"
)

// Target is a server with all settings resolved.
type Target struct {
	// Alias is the name as the user wrote it; ~/.ssh/config is looked up by it.
	Alias string
	Host  string
	Port  int
	User  string

	IdentityFiles  []string
	IdentitiesOnly bool
	// IdentityAgent is the agent socket, "" for SSH_AUTH_SOCK, or "none".
	IdentityAgent string
	// ForwardAgent lets programs on the server use the local agent: the
	// one at ForwardAgentSocket, or else the login agent.
	ForwardAgent       bool
	ForwardAgentSocket string
	// ForwardAgentSet: the config says something about ForwardAgent for
	// this host (otherwise the user may be asked).
	ForwardAgentSet bool
	// ProxyJump lists the jump hosts, first one first.
	ProxyJump []string

	UserKnownHosts   []string
	GlobalKnownHosts []string
	// StrictHostKeyChecking is "yes", "no", "accept-new", or "ask".
	StrictHostKeyChecking string
	HashKnownHosts        bool

	ConnectTimeout      time.Duration
	ServerAliveInterval time.Duration
}

// Address returns host:port.
func (t Target) Address() string {
	return net.JoinHostPort(t.Host, strconv.Itoa(t.Port))
}

// Label returns user@host, with the port if it is not 22.
func (t Target) Label() string {
	label := t.User + "@" + t.Alias
	if t.Port != 22 {
		label += ":" + strconv.Itoa(t.Port)
	}
	return label
}

// Config reads ~/.ssh/config from a home folder.
type Config struct {
	home     string
	settings *sshconfig.UserSettings

	decodeOnce sync.Once
	decoded    []*sshconfig.Config // the user's and the system's file
}

// NewConfig uses the config of the user whose home folder is home.
func NewConfig(home string) *Config {
	settings := &sshconfig.UserSettings{IgnoreErrors: true}
	settings.ConfigFinder(func() string { return filepath.Join(home, ".ssh", "config") })
	return &Config{home: home, settings: settings}
}

// isSet reports whether a config file sets key for alias (settings report
// defaults for keys that are not set).
func (c *Config) isSet(alias, key string) bool {
	c.decodeOnce.Do(func() {
		for _, file := range []string{filepath.Join(c.home, ".ssh", "config"), systemConfigFile()} {
			f, err := os.Open(file)
			if err != nil {
				continue
			}
			if cfg, err := sshconfig.Decode(f); err == nil {
				c.decoded = append(c.decoded, cfg)
			}
			f.Close()
		}
	})
	for _, cfg := range c.decoded {
		if v, err := cfg.Get(alias, key); err == nil && v != "" {
			return true
		}
	}
	return false
}

func systemConfigFile() string {
	if runtime.GOOS == "windows" {
		return filepath.Join(os.Getenv("ProgramData"), "ssh", "ssh_config")
	}
	return "/etc/ssh/ssh_config"
}

// Destination is what the user typed, split into parts.
type Destination struct {
	User string
	Host string
	Port int // 0 if not given
	Path string
	// ForwardAgent is the user's answer for a server whose ForwardAgent is
	// not in the config: "yes", "no", or "" to ask after connecting.
	ForwardAgent string
}

// ParseDestination understands "host", "user@host", "user@host:port",
// "[::1]:2222", "ssh://user@host:port/path", and "user@host:/path".
func ParseDestination(s string) (Destination, error) {
	s = strings.TrimSpace(s)
	if s == "" {
		return Destination{}, errors.New("no server given")
	}
	if strings.HasPrefix(s, "ssh://") || strings.HasPrefix(s, "sftp://") {
		u, err := url.Parse(s)
		if err != nil {
			return Destination{}, err
		}
		d := Destination{Host: u.Hostname(), Path: u.Path}
		if u.User != nil {
			d.User = u.User.Username()
		}
		if p := u.Port(); p != "" {
			if d.Port, err = strconv.Atoi(p); err != nil {
				return Destination{}, fmt.Errorf("bad port %q", p)
			}
		}
		if d.Host == "" {
			return Destination{}, errors.New("no server given")
		}
		return d, nil
	}

	var d Destination
	if at := strings.LastIndex(s, "@"); at >= 0 {
		d.User, s = s[:at], s[at+1:]
	}
	// user@host:/path (scp style)
	if i := strings.Index(s, ":/"); i >= 0 && !strings.HasPrefix(s, "[") {
		d.Path = s[i+1:]
		s = s[:i]
	}
	if host, port, err := net.SplitHostPort(s); err == nil {
		d.Host = host
		if d.Port, err = strconv.Atoi(port); err != nil || d.Port <= 0 {
			return Destination{}, fmt.Errorf("bad port %q", port)
		}
	} else {
		d.Host = strings.TrimSuffix(strings.TrimPrefix(s, "["), "]")
	}
	if d.Host == "" {
		return Destination{}, errors.New("no server given")
	}
	return d, nil
}

// Resolve applies ~/.ssh/config to a destination.
func (c *Config) Resolve(d Destination) (Target, error) {
	alias := d.Host
	get := func(key string) string { return c.settings.Get(alias, key) }

	t := Target{Alias: alias, Host: alias, Port: 22}
	if h := get("HostName"); h != "" {
		t.Host = strings.ReplaceAll(h, "%h", alias)
	}
	switch {
	case d.Port != 0:
		t.Port = d.Port
	default:
		if p, err := strconv.Atoi(get("Port")); err == nil && p > 0 {
			t.Port = p
		}
	}
	t.User = d.User
	if t.User == "" {
		t.User = get("User")
	}
	if t.User == "" {
		if u, err := user.Current(); err == nil {
			t.User = u.Username
			// Windows user names look like DOMAIN\name.
			if i := strings.LastIndex(t.User, `\`); i >= 0 {
				t.User = t.User[i+1:]
			}
		}
	}

	expand := func(p string) string {
		p = strings.NewReplacer("%d", c.home, "%u", t.User, "%h", t.Host, "%r", t.User,
			"%p", strconv.Itoa(t.Port), "%%", "%").Replace(p)
		if p == "~" {
			return c.home
		}
		if strings.HasPrefix(p, "~/") {
			return filepath.Join(c.home, p[2:])
		}
		return p
	}

	files := c.settings.GetAll(alias, "IdentityFile")
	if len(files) == 1 && files[0] == sshconfig.Default("IdentityFile") {
		files = nil
	}
	for _, f := range files {
		t.IdentityFiles = append(t.IdentityFiles, expand(f))
	}
	if len(t.IdentityFiles) == 0 {
		for _, name := range []string{"id_ed25519", "id_ecdsa", "id_rsa"} {
			t.IdentityFiles = append(t.IdentityFiles, filepath.Join(c.home, ".ssh", name))
		}
	}
	t.IdentitiesOnly = strings.EqualFold(get("IdentitiesOnly"), "yes")
	if a := get("IdentityAgent"); a != "" && a != "SSH_AUTH_SOCK" {
		if strings.EqualFold(a, "none") {
			t.IdentityAgent = "none"
		} else {
			t.IdentityAgent = expand(strings.Trim(a, `"`))
		}
	}

	t.ForwardAgentSet = c.isSet(alias, "ForwardAgent")
	switch a := get("ForwardAgent"); {
	case a == "" || strings.EqualFold(a, "no"):
	case strings.EqualFold(a, "yes"):
		t.ForwardAgent = true
	case strings.HasPrefix(a, "$"):
		t.ForwardAgent, t.ForwardAgentSocket = true, os.Getenv(a[1:])
	default:
		t.ForwardAgent, t.ForwardAgentSocket = true, expand(strings.Trim(a, `"`))
	}

	if j := get("ProxyJump"); j != "" && !strings.EqualFold(j, "none") {
		for _, hop := range strings.Split(j, ",") {
			if hop = strings.TrimSpace(hop); hop != "" {
				t.ProxyJump = append(t.ProxyJump, hop)
			}
		}
	}

	for _, f := range strings.Fields(get("UserKnownHostsFile")) {
		t.UserKnownHosts = append(t.UserKnownHosts, expand(f))
	}
	for _, f := range strings.Fields(get("GlobalKnownHostsFile")) {
		t.GlobalKnownHosts = append(t.GlobalKnownHosts, expand(f))
	}
	switch v := strings.ToLower(get("StrictHostKeyChecking")); v {
	case "yes", "no", "accept-new":
		t.StrictHostKeyChecking = v
	case "off":
		t.StrictHostKeyChecking = "no"
	default:
		t.StrictHostKeyChecking = "ask"
	}
	t.HashKnownHosts = strings.EqualFold(get("HashKnownHosts"), "yes")

	t.ConnectTimeout = 15 * time.Second
	if s, err := strconv.Atoi(get("ConnectTimeout")); err == nil && s > 0 {
		t.ConnectTimeout = time.Duration(s) * time.Second
	}
	t.ServerAliveInterval = 30 * time.Second
	if s, err := strconv.Atoi(get("ServerAliveInterval")); err == nil && s > 0 {
		t.ServerAliveInterval = time.Duration(s) * time.Second
	}
	return t, nil
}

// Hosts lists the host names written in ~/.ssh/config (and files it
// includes), without wildcard patterns, sorted.
func (c *Config) Hosts() []string {
	seen := map[string]bool{}
	var visit func(path string, depth int)
	visit = func(path string, depth int) {
		f, err := os.Open(path)
		if err != nil || depth > 5 {
			return
		}
		defer f.Close()
		scanner := bufio.NewScanner(f)
		for scanner.Scan() {
			fields := strings.Fields(strings.ReplaceAll(scanner.Text(), "=", " "))
			if len(fields) < 2 {
				continue
			}
			switch strings.ToLower(fields[0]) {
			case "host":
				for _, h := range fields[1:] {
					if !strings.ContainsAny(h, "*?!") {
						seen[h] = true
					}
				}
			case "include":
				for _, pattern := range fields[1:] {
					if strings.HasPrefix(pattern, "~/") {
						pattern = filepath.Join(c.home, pattern[2:])
					} else if !filepath.IsAbs(pattern) {
						pattern = filepath.Join(c.home, ".ssh", pattern)
					}
					matches, _ := filepath.Glob(pattern)
					for _, m := range matches {
						visit(m, depth+1)
					}
				}
			}
		}
	}
	visit(filepath.Join(c.home, ".ssh", "config"), 0)
	hosts := make([]string, 0, len(seen))
	for h := range seen {
		hosts = append(hosts, h)
	}
	sort.Strings(hosts)
	return hosts
}
