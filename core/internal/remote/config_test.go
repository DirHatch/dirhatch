// SPDX-License-Identifier: MPL-2.0

package remote

import (
	"os"
	"path/filepath"
	"reflect"
	"testing"
	"time"
)

func TestParseDestination(t *testing.T) {
	for in, want := range map[string]Destination{
		"web":                         {Host: "web"},
		"deploy@web":                  {User: "deploy", Host: "web"},
		"deploy@web:2222":             {User: "deploy", Host: "web", Port: 2222},
		"[::1]:2222":                  {Host: "::1", Port: 2222},
		"deploy@web:/var/www":         {User: "deploy", Host: "web", Path: "/var/www"},
		"ssh://deploy@web:2222/srv":   {User: "deploy", Host: "web", Port: 2222, Path: "/srv"},
		"sftp://web/":                 {Host: "web", Path: "/"},
		"me@corp.com@jump.example.io": {User: "me@corp.com", Host: "jump.example.io"},
	} {
		got, err := ParseDestination(in)
		if err != nil || got != want {
			t.Errorf("ParseDestination(%q) = %+v, %v; want %+v", in, got, err, want)
		}
	}
	for _, bad := range []string{"", "  ", "web:abc", "ssh://"} {
		if _, err := ParseDestination(bad); err == nil {
			t.Errorf("ParseDestination(%q) should fail", bad)
		}
	}
}

func writeConfig(t *testing.T, home, text string) {
	t.Helper()
	if err := os.MkdirAll(filepath.Join(home, ".ssh"), 0o700); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(home, ".ssh", "config"), []byte(text), 0o600); err != nil {
		t.Fatal(err)
	}
}

func TestResolve(t *testing.T) {
	home := t.TempDir()
	writeConfig(t, home, `
Host web
  HostName 10.0.0.5
  User deploy
  Port 2200
  IdentityFile ~/.ssh/web_key
  IdentitiesOnly yes
  ProxyJump bastion, jump2
  StrictHostKeyChecking accept-new
  HashKnownHosts yes
  ConnectTimeout 5

Include conf.d/*

Host *.internal
  User ops
`)
	if err := os.MkdirAll(filepath.Join(home, ".ssh", "conf.d"), 0o700); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(home, ".ssh", "conf.d", "db"), []byte("Host db\n  HostName db.internal\n"), 0o600); err != nil {
		t.Fatal(err)
	}
	c := NewConfig(home)

	target, err := c.Resolve(Destination{Host: "web"})
	if err != nil {
		t.Fatal(err)
	}
	want := Target{
		Alias: "web", Host: "10.0.0.5", Port: 2200, User: "deploy",
		IdentityFiles:         []string{filepath.Join(home, ".ssh", "web_key")},
		IdentitiesOnly:        true,
		ProxyJump:             []string{"bastion", "jump2"},
		UserKnownHosts:        []string{filepath.Join(home, ".ssh", "known_hosts"), filepath.Join(home, ".ssh", "known_hosts2")},
		GlobalKnownHosts:      []string{"/etc/ssh/ssh_known_hosts", "/etc/ssh/ssh_known_hosts2"},
		StrictHostKeyChecking: "accept-new",
		HashKnownHosts:        true,
		ConnectTimeout:        5 * time.Second,
		ServerAliveInterval:   30 * time.Second,
	}
	if !reflect.DeepEqual(target, want) {
		t.Fatalf("Resolve(web) =\n%+v\nwant\n%+v", target, want)
	}
	if target.Label() != "deploy@web:2200" {
		t.Fatalf("label %q", target.Label())
	}

	// Values given by the user win over the config.
	target, _ = c.Resolve(Destination{User: "root", Host: "web", Port: 22})
	if target.User != "root" || target.Port != 22 || target.Label() != "root@web" {
		t.Fatalf("override: %+v", target)
	}

	// A host that is not in the config gets the defaults.
	target, _ = c.Resolve(Destination{Host: "example.org"})
	if target.Host != "example.org" || target.Port != 22 || target.StrictHostKeyChecking != "ask" ||
		len(target.IdentityFiles) != 3 || target.User == "" {
		t.Fatalf("defaults: %+v", target)
	}

	if got := c.Hosts(); !reflect.DeepEqual(got, []string{"db", "web"}) {
		t.Fatalf("Hosts() = %v", got)
	}
}
