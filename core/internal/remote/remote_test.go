// SPDX-License-Identifier: MPL-2.0

package remote

import (
	"context"
	"crypto/ed25519"
	"crypto/rand"
	"encoding/pem"
	"errors"
	"fmt"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"sort"
	"strings"
	"sync"
	"testing"
	"time"

	"golang.org/x/crypto/ssh"
	"golang.org/x/crypto/ssh/agent"
	"golang.org/x/crypto/ssh/knownhosts"

	"github.com/DirHatch/dirhatch/core/internal/localfs"
	"github.com/DirHatch/dirhatch/core/internal/testsshd"
)

// scripted answers prompts from a list and records them.
type scripted struct {
	mu      sync.Mutex
	answers map[PromptKind][]string
	asked   []Prompt
	block   bool // wait until the context is cancelled
}

func (s *scripted) prompt(ctx context.Context, p Prompt) (string, error) {
	s.mu.Lock()
	s.asked = append(s.asked, p)
	block := s.block
	var answer string
	ok := len(s.answers[p.Kind]) > 0
	if ok {
		answer, s.answers[p.Kind] = s.answers[p.Kind][0], s.answers[p.Kind][1:]
	}
	s.mu.Unlock()
	if block {
		<-ctx.Done()
		return "", ErrCancelled
	}
	if !ok {
		return "", ErrCancelled
	}
	return answer, nil
}

func (s *scripted) kinds() []PromptKind {
	s.mu.Lock()
	defer s.mu.Unlock()
	var kinds []PromptKind
	for _, p := range s.asked {
		kinds = append(kinds, p.Kind)
	}
	return kinds
}

type env struct {
	home string
	cfg  *Config
}

// newEnv makes a home folder whose ~/.ssh/config points the given aliases at
// test servers. extra is added to every Host block.
func newEnv(t *testing.T, hosts map[string]*testsshd.Server, extra string) *env {
	t.Helper()
	home := t.TempDir()
	var b strings.Builder
	aliases := make([]string, 0, len(hosts))
	for alias := range hosts {
		aliases = append(aliases, alias)
	}
	sort.Strings(aliases)
	for _, alias := range aliases {
		fmt.Fprintf(&b, "Host %s\n  HostName 127.0.0.1\n  Port %d\n  User alice\n%s\n", alias, hosts[alias].Port(), extra)
	}
	fmt.Fprintf(&b, "Host *\n  IdentityAgent none\n  IdentitiesOnly yes\n  GlobalKnownHostsFile ~/.ssh/global_known_hosts\n")
	writeConfig(t, home, b.String())
	return &env{home: home, cfg: NewConfig(home)}
}

func (e *env) knownHosts(t *testing.T) string {
	t.Helper()
	data, _ := os.ReadFile(filepath.Join(e.home, ".ssh", "known_hosts"))
	return string(data)
}

func (e *env) trust(t *testing.T, s *testsshd.Server, key ssh.PublicKey) {
	t.Helper()
	line := knownhosts.Line([]string{knownhosts.Normalize(s.Addr)}, key) + "\n"
	f, err := os.OpenFile(filepath.Join(e.home, ".ssh", "known_hosts"), os.O_CREATE|os.O_APPEND|os.O_WRONLY, 0o600)
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	f.WriteString(line)
}

func startServer(t *testing.T, opts testsshd.Options) *testsshd.Server {
	t.Helper()
	if opts.User == "" {
		opts.User = "alice"
	}
	s, err := testsshd.Start(opts)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(s.Close)
	return s
}

func connect(t *testing.T, e *env, dest string, p *scripted) (*Connection, error) {
	t.Helper()
	d, err := ParseDestination(dest)
	if err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
	defer cancel()
	c, err := Connect(ctx, e.cfg, d, p.prompt)
	if c != nil {
		t.Cleanup(c.Close)
	}
	return c, err
}

func errorCode(err error) string {
	var re *Error
	if errors.As(err, &re) {
		return re.Code
	}
	var le *localfs.Error
	if errors.As(err, &le) {
		return le.Code
	}
	return fmt.Sprint(err)
}

func TestPasswordAndNewHostKey(t *testing.T) {
	server := startServer(t, testsshd.Options{Password: "secret", Root: t.TempDir()})
	e := newEnv(t, map[string]*testsshd.Server{"test": server}, "")

	p := &scripted{answers: map[PromptKind][]string{PromptHostKey: {"yes"}, PromptPassword: {"wrong", "secret"}}}
	c, err := connect(t, e, "test", p)
	if err != nil {
		t.Fatal(err)
	}
	if got := p.kinds(); fmt.Sprint(got) != fmt.Sprint([]PromptKind{PromptHostKey, PromptPassword, PromptPassword}) {
		t.Fatalf("prompts %v", got)
	}
	if p.asked[0].Fingerprint != ssh.FingerprintSHA256(server.HostKey.PublicKey()) {
		t.Fatalf("fingerprint %q", p.asked[0].Fingerprint)
	}
	if c.Target.Label() != "alice@test:"+fmt.Sprint(server.Port()) {
		t.Fatalf("label %q", c.Target.Label())
	}
	if !strings.Contains(e.knownHosts(t), "[127.0.0.1]:"+fmt.Sprint(server.Port())+" ssh-ed25519 ") {
		t.Fatalf("known_hosts: %q", e.knownHosts(t))
	}

	// The key is known now: only the password is asked.
	p2 := &scripted{answers: map[PromptKind][]string{PromptPassword: {"secret"}}}
	if _, err := connect(t, e, "test", p2); err != nil {
		t.Fatal(err)
	}
	if got := p2.kinds(); fmt.Sprint(got) != fmt.Sprint([]PromptKind{PromptPassword}) {
		t.Fatalf("second connection prompts %v", got)
	}
}

func TestHostKeyRules(t *testing.T) {
	server := startServer(t, testsshd.Options{Password: "secret"})
	password := func() *scripted {
		return &scripted{answers: map[PromptKind][]string{PromptPassword: {"secret"}}}
	}

	t.Run("rejected", func(t *testing.T) {
		e := newEnv(t, map[string]*testsshd.Server{"test": server}, "")
		_, err := connect(t, e, "test", &scripted{answers: map[PromptKind][]string{PromptHostKey: {"no"}}})
		if errorCode(err) != CodeHostKeyRejected || e.knownHosts(t) != "" {
			t.Fatalf("err %v, known_hosts %q", err, e.knownHosts(t))
		}
	})
	_, other, _ := ed25519.GenerateKey(rand.Reader)
	otherSigner, _ := ssh.NewSignerFromKey(other)
	otherLine := func(marker string) string {
		return marker + knownhosts.Line([]string{knownhosts.Normalize(server.Addr)}, otherSigner.PublicKey()) + "\n"
	}
	t.Run("changed key is refused", func(t *testing.T) {
		e := newEnv(t, map[string]*testsshd.Server{"test": server}, "")
		e.trust(t, server, otherSigner.PublicKey())
		before := e.knownHosts(t)
		p := password()
		_, err := connect(t, e, "test", p)
		if errorCode(err) != CodeHostKeyChanged || fmt.Sprint(p.kinds()) != fmt.Sprint([]PromptKind{PromptHostKeyChanged}) {
			t.Fatalf("err %v, prompts %v", err, p.kinds())
		}
		if !strings.Contains(p.asked[0].Message, ssh.FingerprintSHA256(otherSigner.PublicKey())) ||
			p.asked[0].Fingerprint != ssh.FingerprintSHA256(server.HostKey.PublicKey()) {
			t.Fatalf("prompt %+v", p.asked[0])
		}
		if e.knownHosts(t) != before {
			t.Fatalf("known_hosts changed: %q", e.knownHosts(t))
		}
	})
	t.Run("changed key is replaced", func(t *testing.T) {
		e := newEnv(t, map[string]*testsshd.Server{"test": server}, "")
		unrelated := "other.example ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl\n"
		before := "# comment\n" + otherLine("") + unrelated
		os.WriteFile(filepath.Join(e.home, ".ssh", "known_hosts"), []byte(before), 0o600)
		p := password()
		p.answers[PromptHostKeyChanged] = []string{"yes"}
		if _, err := connect(t, e, "test", p); err != nil {
			t.Fatal(err)
		}
		want := "# comment\n" + unrelated + knownhosts.Line([]string{knownhosts.Normalize(server.Addr)}, server.HostKey.PublicKey()) + "\n"
		if got := e.knownHosts(t); got != want {
			t.Fatalf("known_hosts %q, want %q", got, want)
		}
		if old, _ := os.ReadFile(filepath.Join(e.home, ".ssh", "known_hosts.old")); string(old) != before {
			t.Fatalf("known_hosts.old %q", old)
		}
		// The new key is trusted now.
		p2 := password()
		if _, err := connect(t, e, "test", p2); err != nil || fmt.Sprint(p2.kinds()) != fmt.Sprint([]PromptKind{PromptPassword}) {
			t.Fatalf("err %v, prompts %v", err, p2.kinds())
		}
	})
	for name, setup := range map[string]func(e *env){
		"strict yes": func(e *env) { e.trust(t, server, otherSigner.PublicKey()) },
		"global known_hosts": func(e *env) {
			os.WriteFile(filepath.Join(e.home, ".ssh", "global_known_hosts"), []byte(otherLine("")), 0o600)
		},
		"cert authority": func(e *env) {
			os.WriteFile(filepath.Join(e.home, ".ssh", "known_hosts"), []byte(otherLine("@cert-authority ")), 0o600)
		},
	} {
		t.Run("changed key is not asked about with "+name, func(t *testing.T) {
			extra := ""
			if name == "strict yes" {
				extra = "  StrictHostKeyChecking yes\n"
			}
			e := newEnv(t, map[string]*testsshd.Server{"test": server}, extra)
			setup(e)
			p := password()
			p.answers[PromptHostKeyChanged] = []string{"yes"}
			_, err := connect(t, e, "test", p)
			if errorCode(err) != CodeHostKeyChanged || len(p.asked) != 0 {
				t.Fatalf("err %v, prompts %v", err, p.kinds())
			}
		})
	}
	t.Run("strict yes refuses unknown hosts", func(t *testing.T) {
		e := newEnv(t, map[string]*testsshd.Server{"test": server}, "  StrictHostKeyChecking yes\n")
		_, err := connect(t, e, "test", password())
		if errorCode(err) != CodeHostKeyUnknown {
			t.Fatalf("err %v", err)
		}
	})
	t.Run("accept-new adds hashed keys without asking", func(t *testing.T) {
		e := newEnv(t, map[string]*testsshd.Server{"test": server}, "  StrictHostKeyChecking accept-new\n  HashKnownHosts yes\n")
		p := password()
		if _, err := connect(t, e, "test", p); err != nil {
			t.Fatal(err)
		}
		if fmt.Sprint(p.kinds()) != fmt.Sprint([]PromptKind{PromptPassword}) || !strings.HasPrefix(e.knownHosts(t), "|1|") {
			t.Fatalf("prompts %v, known_hosts %q", p.kinds(), e.knownHosts(t))
		}
	})
}

func writeKey(t *testing.T, dir, name, passphrase string) ssh.PublicKey {
	t.Helper()
	_, priv, _ := ed25519.GenerateKey(rand.Reader)
	var block *pem.Block
	var err error
	if passphrase == "" {
		block, err = ssh.MarshalPrivateKey(priv, "")
	} else {
		block, err = ssh.MarshalPrivateKeyWithPassphrase(priv, "", []byte(passphrase))
	}
	if err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(dir, name), pem.EncodeToMemory(block), 0o600); err != nil {
		t.Fatal(err)
	}
	signer, _ := ssh.NewSignerFromKey(priv)
	return signer.PublicKey()
}

func TestEncryptedKeyAsksPassphraseOnlyForAcceptedKey(t *testing.T) {
	keys := t.TempDir()
	writeKey(t, keys, "other", "not asked")
	accepted := writeKey(t, keys, "accepted", "pass phrase")
	server := startServer(t, testsshd.Options{AuthorizedKeys: []ssh.PublicKey{accepted}})
	e := newEnv(t, map[string]*testsshd.Server{"test": server}, fmt.Sprintf(
		"  IdentityFile %s\n  IdentityFile %s\n", filepath.Join(keys, "other"), filepath.Join(keys, "accepted")))
	e.trust(t, server, server.HostKey.PublicKey())

	p := &scripted{answers: map[PromptKind][]string{PromptPassphrase: {"wrong", "pass phrase"}}}
	if _, err := connect(t, e, "test", p); err != nil {
		t.Fatal(err)
	}
	if fmt.Sprint(p.kinds()) != fmt.Sprint([]PromptKind{PromptPassphrase, PromptPassphrase}) {
		t.Fatalf("prompts %v", p.kinds())
	}
	for _, asked := range p.asked {
		if !strings.Contains(asked.Message, "accepted") {
			t.Fatalf("asked about the wrong key: %q", asked.Message)
		}
	}
}

func mustRead(t *testing.T, path string) string {
	t.Helper()
	data, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	return string(data)
}

// startAgent runs an SSH agent holding key and returns its socket.
func startAgent(t *testing.T, key any) string {
	t.Helper()
	// Unix socket paths are short: keep it out of the long test folder.
	dir, err := os.MkdirTemp("", "agent")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { os.RemoveAll(dir) })
	socket := filepath.Join(dir, "a.sock")
	listener, err := net.Listen("unix", socket)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { listener.Close() })
	keyring := agent.NewKeyring()
	if err := keyring.Add(agent.AddedKey{PrivateKey: key}); err != nil {
		t.Fatal(err)
	}
	go func() {
		for {
			conn, err := listener.Accept()
			if err != nil {
				return
			}
			go agent.ServeAgent(keyring, conn)
		}
	}()
	return socket
}

func TestAgentForwarding(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("uses a Unix socket and a POSIX shell")
	}
	if _, err := exec.LookPath("ssh-add"); err != nil {
		t.Skip("needs ssh-add")
	}
	_, priv, _ := ed25519.GenerateKey(rand.Reader)
	signer, _ := ssh.NewSignerFromKey(priv)
	fingerprint := ssh.FingerprintSHA256(signer.PublicKey())
	socket := startAgent(t, priv)

	for _, forward := range []bool{true, false} {
		t.Run(fmt.Sprintf("ForwardAgent=%v", forward), func(t *testing.T) {
			server := startServer(t, testsshd.Options{AuthorizedKeys: []ssh.PublicKey{signer.PublicKey()}})
			config := "  IdentityAgent " + socket + "\n  IdentitiesOnly no\n"
			if forward {
				config += "  ForwardAgent yes\n"
			}
			e := newEnv(t, map[string]*testsshd.Server{"test": server}, config)
			e.trust(t, server, server.HostKey.PublicKey())
			c, err := connect(t, e, "test", &scripted{})
			if err != nil {
				t.Fatal(err)
			}
			ctx, cancel := context.WithCancel(context.Background())
			defer cancel()
			shell, err := c.OpenTerminal(ctx, TerminalOptions{Cols: 200, Rows: 30})
			if err != nil {
				t.Fatal(err)
			}
			out := &output{}
			go shell.Run(ctx, out.add)
			// Twice: the second time uses the already set up forwarding.
			for i := 0; i < 2; i++ {
				shell.Write([]byte(fmt.Sprintf("ssh-add -l; echo listed-$((%d+1))\r", i)))
				out.waitFor(t, fmt.Sprintf("listed-%d", i+1))
			}
			if got := strings.Contains(out.String(), fingerprint); got != forward {
				t.Fatalf("key listed on the server: %v, want %v; output %q", got, forward, out.String())
			}
		})
	}
}

// Without ForwardAgent, a direct copy forwards the agent only while it runs,
// although sshd keeps the agent socket until the connection ends.
func TestAgentOnlyDuringDirectCopy(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("uses a Unix socket")
	}
	_, priv, _ := ed25519.GenerateKey(rand.Reader)
	signer, _ := ssh.NewSignerFromKey(priv)
	server := startServer(t, testsshd.Options{AuthorizedKeys: []ssh.PublicKey{signer.PublicKey()}})
	e := newEnv(t, map[string]*testsshd.Server{"test": server},
		"  IdentityAgent "+startAgent(t, priv)+"\n  IdentitiesOnly no\n  ForwardAgent no\n")
	e.trust(t, server, server.HostKey.PublicKey())
	c, err := connect(t, e, "test", &scripted{})
	if err != nil {
		t.Fatal(err)
	}

	done := c.allowAgent()
	session, err := c.client.NewSession()
	if err != nil {
		t.Fatal(err)
	}
	if err := c.requestAgent(session); err != nil {
		t.Fatal(err)
	}
	session.Close()
	socket, err := c.output(context.Background(), `printf '%s' "$SSH_AUTH_SOCK"`)
	if err != nil || socket == "" {
		t.Fatalf("no agent socket on the server: %q, %v", socket, err)
	}
	list := func() error {
		conn, err := net.Dial("unix", socket)
		if err != nil {
			return err
		}
		defer conn.Close()
		_, err = agent.NewClient(conn).List()
		return err
	}
	if err := list(); err != nil {
		t.Fatalf("the copy cannot use the agent: %v", err)
	}
	held, err := net.Dial("unix", socket)
	if err != nil {
		t.Fatal(err)
	}
	defer held.Close()
	heldAgent := agent.NewClient(held)
	if _, err := heldAgent.List(); err != nil {
		t.Fatal(err)
	}

	done()
	if err := list(); err == nil {
		t.Fatal("the server can use the agent after the copy")
	}
	if _, err := heldAgent.List(); err == nil {
		t.Fatal("an agent connection opened during the copy is still open")
	}
}

func TestTerminalEndsWithLostConnection(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("the test server runs POSIX shells")
	}
	server := startServer(t, testsshd.Options{Password: "secret"})
	e := newEnv(t, map[string]*testsshd.Server{"test": server}, "")
	e.trust(t, server, server.HostKey.PublicKey())
	// The shell's channel can end just before the client notices that the
	// connection is gone.
	for i := 0; i < 2; i++ {
		c, err := connect(t, e, "test", &scripted{answers: map[PromptKind][]string{PromptPassword: {"secret"}}})
		if err != nil {
			t.Fatal(err)
		}
		shell, err := c.OpenTerminal(context.Background(), TerminalOptions{Cols: 80, Rows: 24})
		if err != nil {
			t.Fatal(err)
		}
		out := &output{}
		done := make(chan int, 1)
		go func() { done <- shell.Run(context.Background(), out.add) }()
		shell.Write([]byte("echo up-$((1+1))\r"))
		out.waitFor(t, "up-2")
		server.DropConnectionsSessionsFirst(200 * time.Millisecond)
		select {
		case <-done:
		case <-time.After(15 * time.Second):
			t.Fatal("the shell did not end")
		}
		if !c.Lost() {
			t.Fatalf("round %d: the shell ended, but the connection is not reported lost", i)
		}
	}
}

func TestAgentLogin(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("uses a Unix socket")
	}
	_, priv, _ := ed25519.GenerateKey(rand.Reader)
	signer, _ := ssh.NewSignerFromKey(priv)
	server := startServer(t, testsshd.Options{AuthorizedKeys: []ssh.PublicKey{signer.PublicKey()}})
	socket := startAgent(t, priv)

	// ForwardAgent set: the question about it is tested on its own.
	e := newEnv(t, map[string]*testsshd.Server{"test": server},
		"  IdentityAgent "+socket+"\n  IdentitiesOnly no\n  ForwardAgent no\n")
	e.trust(t, server, server.HostKey.PublicKey())
	p := &scripted{}
	if _, err := connect(t, e, "test", p); err != nil {
		t.Fatal(err)
	}
	if len(p.asked) != 0 {
		t.Fatalf("prompts %v", p.kinds())
	}
}

func TestKeyboardInteractiveWrongPasswordAndCancel(t *testing.T) {
	server := startServer(t, testsshd.Options{KeyboardInteractive: "123456", Password: "secret"})
	e := newEnv(t, map[string]*testsshd.Server{"test": server}, "")
	e.trust(t, server, server.HostKey.PublicKey())

	p := &scripted{answers: map[PromptKind][]string{PromptKeyboardInteractive: {"123456"}}}
	if _, err := connect(t, e, "test", p); err != nil {
		t.Fatal(err)
	}
	if !strings.Contains(p.asked[0].Message, "Code:") || p.asked[0].Echo {
		t.Fatalf("prompt %+v", p.asked[0])
	}

	p = &scripted{answers: map[PromptKind][]string{PromptKeyboardInteractive: {"0"}, PromptPassword: {"a", "b", "c"}}}
	if _, err := connect(t, e, "test", p); errorCode(err) != CodeAuthFailed {
		t.Fatalf("wrong answers: %v", err)
	}

	p = &scripted{block: true}
	ctx, cancel := context.WithCancel(context.Background())
	go func() {
		time.Sleep(200 * time.Millisecond)
		cancel()
	}()
	d, _ := ParseDestination("test")
	if _, err := Connect(ctx, e.cfg, d, p.prompt); errorCode(err) != CodeCancelled {
		t.Fatalf("cancel: %v", err)
	}
}

func TestProxyJump(t *testing.T) {
	jump := startServer(t, testsshd.Options{Password: "jump-secret"})
	target := startServer(t, testsshd.Options{Password: "secret"})
	e := newEnv(t, map[string]*testsshd.Server{"jump": jump, "target": target}, "")
	// Point "target" through "jump".
	config := strings.Replace(mustRead(t, filepath.Join(e.home, ".ssh", "config")),
		fmt.Sprintf("Port %d\n", target.Port()), fmt.Sprintf("Port %d\n  ProxyJump jump\n", target.Port()), 1)
	writeConfig(t, e.home, config)
	e.cfg = NewConfig(e.home)
	e.trust(t, jump, jump.HostKey.PublicKey())
	e.trust(t, target, target.HostKey.PublicKey())

	p := &scripted{answers: map[PromptKind][]string{PromptPassword: {"jump-secret", "secret"}}}
	c, err := connect(t, e, "target", p)
	if err != nil {
		t.Fatal(err)
	}
	if jump.Forwards.Load() != 1 || len(p.asked) != 2 || !strings.HasPrefix(p.asked[0].Host, "alice@jump") {
		t.Fatalf("forwards %d, prompts %+v", jump.Forwards.Load(), p.asked)
	}
	c.Close()
}

func TestListRemoteFolder(t *testing.T) {
	root := t.TempDir()
	for i := range 5 {
		os.WriteFile(filepath.Join(root, fmt.Sprintf("f%d", i)), []byte("abc"), 0o644)
	}
	os.Mkdir(filepath.Join(root, "sub"), 0o755)
	withLinks := runtime.GOOS != "windows"
	if withLinks {
		os.Symlink("sub", filepath.Join(root, "link"))
	}
	server := startServer(t, testsshd.Options{Password: "secret", Root: root})
	e := newEnv(t, map[string]*testsshd.Server{"test": server}, "")
	e.trust(t, server, server.HostKey.PublicKey())
	c, err := connect(t, e, "test", &scripted{answers: map[PromptKind][]string{PromptPassword: {"secret"}}})
	if err != nil {
		t.Fatal(err)
	}

	dir := c.Resolve("", "")
	if dir != filepath.ToSlash(root) && !strings.HasSuffix(dir, filepath.Base(root)) {
		t.Fatalf("home %q, want %q", dir, root)
	}
	var pages [][]localfs.Entry
	n, err := c.List(context.Background(), dir, localfs.ListOptions{FirstPageSize: 2, PageSize: 3},
		func() error { return nil },
		func(p []localfs.Entry) error { pages = append(pages, append([]localfs.Entry(nil), p...)); return nil })
	if err != nil {
		t.Fatal(err)
	}
	want := 6
	if withLinks {
		want = 7
	}
	if n != want || len(pages[0]) != 2 {
		t.Fatalf("got %d entries in pages %d", n, len(pages))
	}
	byName := map[string]localfs.Entry{}
	for _, p := range pages {
		for _, e := range p {
			byName[e.Name] = e
		}
	}
	if byName["f0"].Size != 3 || byName["sub"].Type != localfs.TypeDirectory {
		t.Fatalf("entries %+v", byName)
	}
	if withLinks && (byName["link"].Type != localfs.TypeSymlink || byName["link"].TargetType != localfs.TypeDirectory) {
		t.Fatalf("link %+v", byName["link"])
	}

	if c.Resolve(dir, "..") != pathDir(dir) {
		t.Fatalf("parent of %q", dir)
	}
	_, err = c.List(context.Background(), c.Resolve(dir, "missing"), localfs.DefaultListOptions,
		func() error { return nil }, func([]localfs.Entry) error { return nil })
	if errorCode(err) != localfs.CodeNotFound {
		t.Fatalf("missing: %v", err)
	}
	_, err = c.List(context.Background(), c.Resolve(dir, "f0"), localfs.DefaultListOptions,
		func() error { return nil }, func([]localfs.Entry) error { return nil })
	if errorCode(err) != localfs.CodeNotADirectory {
		t.Fatalf("file: %v", err)
	}

	server.DropConnections()
	deadline := time.Now().Add(5 * time.Second)
	for !c.Lost() && time.Now().Before(deadline) {
		time.Sleep(10 * time.Millisecond)
	}
	_, err = c.List(context.Background(), dir, localfs.DefaultListOptions,
		func() error { return nil }, func([]localfs.Entry) error { return nil })
	if errorCode(err) != CodeConnectionLost {
		t.Fatalf("after drop: %v", err)
	}
}

func pathDir(p string) string {
	i := strings.LastIndex(p, "/")
	if i <= 0 {
		return "/"
	}
	return p[:i]
}

// output collects a shell's output for tests.
type output struct {
	mu  sync.Mutex
	buf strings.Builder
}

func (o *output) add(b []byte) {
	o.mu.Lock()
	o.buf.Write(b)
	o.mu.Unlock()
}

func (o *output) String() string {
	o.mu.Lock()
	defer o.mu.Unlock()
	return o.buf.String()
}

func (o *output) waitFor(t *testing.T, text string) {
	t.Helper()
	deadline := time.Now().Add(15 * time.Second)
	for {
		got := o.String()
		if strings.Contains(got, text) {
			return
		}
		if time.Now().After(deadline) {
			t.Fatalf("output %q does not contain %q", got, text)
		}
		time.Sleep(10 * time.Millisecond)
	}
}

func percentEncode(p string) string {
	var b strings.Builder
	for _, c := range []byte(p) {
		switch {
		case c >= 'a' && c <= 'z', c >= 'A' && c <= 'Z', c >= '0' && c <= '9', strings.IndexByte("/._~-", c) >= 0:
			b.WriteByte(c)
		default:
			fmt.Fprintf(&b, "%%%02X", c)
		}
	}
	return b.String()
}

func TestRemoteTerminal(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("the test server runs POSIX shells")
	}
	root, err := filepath.EvalSymlinks(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	dir := filepath.Join(root, "sub dir")
	os.Mkdir(dir, 0o755)
	server := startServer(t, testsshd.Options{Password: "secret", Root: root})
	e := newEnv(t, map[string]*testsshd.Server{"test": server}, "")
	e.trust(t, server, server.HostKey.PublicKey())
	c, err := connect(t, e, "test", &scripted{answers: map[PromptKind][]string{PromptPassword: {"secret"}}})
	if err != nil {
		t.Fatal(err)
	}

	open := func(ctx context.Context) (*Shell, *output, chan int) {
		shell, err := c.OpenTerminal(ctx, TerminalOptions{Dir: dir, Cols: 100, Rows: 30, Integration: true, Version: "test",
			Token: "tok3n"})
		if err != nil {
			t.Fatal(err)
		}
		out := &output{}
		done := make(chan int, 1)
		go func() { done <- shell.Run(ctx, out.add) }()
		return shell, out, done
	}

	shell, out, done := open(context.Background())
	if shell.Program() != os.Getenv("SHELL") && os.Getenv("SHELL") != "" {
		t.Fatalf("program %q, want the server's $SHELL %q", shell.Program(), os.Getenv("SHELL"))
	}
	hooked := shell.IntegrationScript() != ""
	if hooked {
		if _, err := os.Stat(shell.IntegrationScript()); err != nil {
			t.Fatalf("hook script not uploaded: %v", err)
		}
		out.waitFor(t, percentEncode(dir)+"\a")
		out.waitFor(t, "\x1b]133;B;token=tok3n\a")
	}
	shell.Write([]byte("echo remote-$((1+1)); stty size\r"))
	out.waitFor(t, "remote-2")
	out.waitFor(t, "30 100")
	if err := shell.Resize(120, 40); err != nil {
		t.Fatal(err)
	}
	shell.Write([]byte("stty size\r"))
	out.waitFor(t, "40 120")
	// Ctrl+S must not stop the output (XON/XOFF flow control is off).
	shell.Write([]byte("stty -a\r"))
	out.waitFor(t, "-ixon")
	shell.Write([]byte("exit 3\r"))
	select {
	case code := <-done:
		if code != 3 {
			t.Fatalf("exit code %d, want 3", code)
		}
	case <-time.After(15 * time.Second):
		t.Fatal("shell did not exit")
	}

	// A second shell reuses the uploaded scripts; closing it hangs it up.
	ctx, cancel := context.WithCancel(context.Background())
	second, _, done := open(ctx)
	if hooked && second.IntegrationScript() != shell.IntegrationScript() {
		t.Fatalf("scripts uploaded again: %q", second.IntegrationScript())
	}
	cancel()
	select {
	case code := <-done:
		if code != -1 {
			t.Fatalf("closed shell exit code %d, want -1", code)
		}
	case <-time.After(10 * time.Second):
		t.Fatal("closing the shell did not end it")
	}
}

func TestForwardAgentQuestion(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("uses a Unix socket")
	}
	_, priv, _ := ed25519.GenerateKey(rand.Reader)
	socket := startAgent(t, priv)
	server := startServer(t, testsshd.Options{Password: "secret"})
	for _, tc := range []struct {
		name, extra, answer, remembered string
		asked, forward                  bool
	}{
		{"not configured: asked", "  IdentityAgent " + socket + "\n", "yes", "", true, true},
		{"not configured: declined", "  IdentityAgent " + socket + "\n", "no", "", true, false},
		{"remembered", "  IdentityAgent " + socket + "\n", "", "yes", false, true},
		{"configured", "  IdentityAgent " + socket + "\n  ForwardAgent no\n", "", "", false, false},
		{"no agent", "", "", "", false, false},
	} {
		t.Run(tc.name, func(t *testing.T) {
			e := newEnv(t, map[string]*testsshd.Server{"test": server}, tc.extra)
			e.trust(t, server, server.HostKey.PublicKey())
			p := &scripted{answers: map[PromptKind][]string{PromptPassword: {"secret"}}}
			if tc.answer != "" {
				p.answers[PromptForwardAgent] = []string{tc.answer}
			}
			d, _ := ParseDestination("test")
			d.ForwardAgent = tc.remembered
			c, err := Connect(context.Background(), e.cfg, d, p.prompt)
			if err != nil {
				t.Fatal(err)
			}
			defer c.Close()
			asked := false
			for _, q := range p.asked {
				asked = asked || q.Kind == PromptForwardAgent
			}
			if asked != tc.asked || c.Target.ForwardAgent != tc.forward {
				t.Fatalf("asked %v, forward %v", asked, c.Target.ForwardAgent)
			}
		})
	}
}
