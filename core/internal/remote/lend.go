// SPDX-License-Identifier: MPL-2.0

package remote

import (
	"context"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path"
	"regexp"
	"runtime"
	"strconv"
	"strings"
	"time"

	"github.com/pkg/sftp"

	"github.com/DirHatch/dirhatch/core/internal/accounts"
	"github.com/DirHatch/dirhatch/core/internal/terminal"
)

// Lends: a root shell in a terminal serves SFTP on two named pipes and
// prints where they are (lend.sh in the shell integration, ADR-0014).
// OpenLocalLend and Connection.OpenLend check who owns them, open them, and
// return a Connection that has SFTP only.

// Error codes of lends.
const (
	// CodeLendRefused: the folder or the pipes are not what lend.sh makes.
	CodeLendRefused = "lend_refused"
	// CodeLendFailed: the server did not answer on the pipes.
	CodeLendFailed = "lend_failed"
)

// Lend is what a root shell's hooks report with OSC 6973;lend.
type Lend struct {
	Dir   string
	Token string
	// BaseUID is the user of the shell DirHatch started; the pipes must be
	// theirs.
	BaseUID uint32
}

// lendTimeout limits opening the pipes and the first SFTP answer. lend.sh
// stops waiting after 10 seconds.
const lendTimeout = 8 * time.Second

var (
	lendDir   = regexp.MustCompile(`^/tmp/dirhatch-lend\.[A-Za-z0-9]+$`)
	lendToken = regexp.MustCompile(`^[0-9a-f]{32}$`)
)

func lendRefused(format string, args ...any) error {
	return &Error{Code: CodeLendRefused, Err: fmt.Errorf(format, args...)}
}

func lendFailed(err error) error {
	return &Error{Code: CodeLendFailed, Err: fmt.Errorf("the root shell's SFTP server did not answer: %w", err)}
}

// checkLend makes sure that l.Dir is a folder that only root can change
// (so nobody can swap the pipes) and that the pipes belong to the base
// user (so nobody else can open them). Only root can create such a folder:
// text printed in a terminal cannot fake a root panel. uid returns the
// owner of a file.
func checkLend(l Lend, lstat func(string) (fs.FileInfo, error), uid func(fs.FileInfo) (uint32, bool)) error {
	if !lendDir.MatchString(l.Dir) || !lendToken.MatchString(l.Token) {
		return lendRefused("%q is not a folder from DirHatch's root shell hooks", l.Dir)
	}
	info, err := lstat(l.Dir)
	if err != nil {
		return lendRefused("%s: %w", l.Dir, err)
	}
	owner, ok := uid(info)
	special := fs.ModeSymlink | fs.ModeSetuid | fs.ModeSetgid | fs.ModeSticky
	if !ok || !info.IsDir() || info.Mode()&special != 0 || owner != 0 || info.Mode().Perm() != 0o711 {
		return lendRefused("%s is not a folder that only root can change", l.Dir)
	}
	for _, name := range []string{"in", "out"} {
		p := path.Join(l.Dir, name)
		info, err := lstat(p)
		if err != nil {
			return lendRefused("%s: %w", p, err)
		}
		owner, ok := uid(info)
		if !ok || info.Mode().Type() != fs.ModeNamedPipe || owner != l.BaseUID || info.Mode().Perm() != 0o600 {
			return lendRefused("%s is not a pipe that only uid %d can open", p, l.BaseUID)
		}
	}
	return nil
}

// OpenLend opens the SFTP server that a root shell on this server lends.
// The pipes are opened through the user's own SSH connection.
func (c *Connection) OpenLend(ctx context.Context, l Lend) (*Connection, error) {
	if c.client == nil {
		return nil, lendRefused("a root panel cannot lend again")
	}
	if err := checkLend(l, c.sftp.Lstat, sftpUID); err != nil {
		return nil, err
	}
	return c.openLend(ctx, l)
}

// openLend opens the pipes of a checked lend over the SSH connection.
func (c *Connection) openLend(ctx context.Context, l Lend) (*Connection, error) {
	session, err := c.client.NewSession()
	if err != nil {
		return nil, c.terminalError(err)
	}
	stdin, err := session.StdinPipe()
	if err != nil {
		session.Close()
		return nil, lendFailed(err)
	}
	stdout, err := session.StdoutPipe()
	if err != nil {
		session.Close()
		return nil, lendFailed(err)
	}
	session.Stderr = io.Discard
	// Both pipes at once: the server opens "in" first, then "out".
	command := `sh -c 'cat <"$1/out" & exec cat >"$1/in"' sh ` + terminal.ShellQuote(l.Dir)
	if err := session.Start(command); err != nil {
		session.Close()
		return nil, lendFailed(err)
	}
	target := c.Target
	target.User = "root"
	lend, err := newLend(ctx, target, stdout, stdin, l, func() { _ = session.Close() })
	if err != nil {
		return nil, err
	}
	// The lend ends with the connection it runs over.
	go func() {
		select {
		case <-c.lost:
			lend.Close()
		case <-lend.lost:
		}
	}()
	return lend, nil
}

// OpenLocalLend opens the SFTP server that a root shell on this computer
// lends.
func OpenLocalLend(ctx context.Context, l Lend) (*Connection, error) {
	if runtime.GOOS == "windows" {
		return nil, lendRefused("not on Windows")
	}
	if int64(l.BaseUID) != int64(os.Getuid()) {
		return nil, lendRefused("uid %d is not the user DirHatch runs as", l.BaseUID)
	}
	if err := checkLend(l, os.Lstat, localUID); err != nil {
		return nil, err
	}
	return openLocalLend(ctx, l)
}

// openLocalLend opens the pipes of a checked lend on this computer.
func openLocalLend(ctx context.Context, l Lend) (*Connection, error) {
	in, out, err := openLocalPipes(ctx, l.Dir)
	if err != nil {
		return nil, lendFailed(err)
	}
	host, _ := os.Hostname()
	target := Target{Alias: host, Host: host, Port: 22, User: "root"}
	lend, err := newLend(ctx, target, out, in, l, func() {
		in.Close()
		out.Close()
	})
	if err != nil {
		return nil, err
	}
	lend.localLend = true
	return lend, nil
}

// openLocalPipes opens "in" for writing and "out" for reading. The server
// opens "in" first (it waits for a writer), then "out".
func openLocalPipes(ctx context.Context, dir string) (in, out *os.File, err error) {
	ctx, cancel := context.WithTimeout(ctx, lendTimeout)
	defer cancel()
	inPath, outPath := path.Join(dir, "in"), path.Join(dir, "out")
	// Without waiting: this fails until the server waits for a writer.
	for {
		in, err = openPipeNonblock(inPath)
		if err == nil {
			break
		}
		if !errors.Is(err, errNoReader) {
			return nil, nil, err
		}
		select {
		case <-ctx.Done():
			return nil, nil, ctx.Err()
		case <-time.After(20 * time.Millisecond):
		}
	}

	type result struct {
		f   *os.File
		err error
	}
	opened := make(chan result, 1)
	go func() {
		f, err := os.Open(outPath)
		opened <- result{f, err}
	}()
	select {
	case r := <-opened:
		if r.err != nil {
			in.Close()
			return nil, nil, r.err
		}
		return in, r.f, nil
	case <-ctx.Done():
		// Become the writer ourselves, so the waiting open returns.
		if w, err := openPipeNonblock(outPath); err == nil {
			w.Close()
		}
		if r := <-opened; r.f != nil {
			r.f.Close()
		}
		in.Close()
		return nil, nil, ctx.Err()
	}
}

// newLend writes the token and starts SFTP on the pipes.
func newLend(ctx context.Context, target Target, r io.Reader, w io.WriteCloser, l Lend,
	closePipes func()) (*Connection, error) {
	type result struct {
		client *sftp.Client
		home   string
		groups []uint32
		err    error
	}
	started := make(chan result, 1)
	go func() {
		if _, err := io.WriteString(w, l.Token+"\n"); err != nil {
			started <- result{err: err}
			return
		}
		client, err := sftp.NewClientPipe(r, w)
		if err != nil {
			started <- result{err: err}
			return
		}
		home, err := client.Getwd()
		if err != nil || home == "" {
			home = "/"
		}
		started <- result{client: client, home: home, groups: lendGroups(client, l.BaseUID)}
	}()

	timer := time.NewTimer(lendTimeout)
	defer timer.Stop()
	var res result
	select {
	case res = <-started:
	case <-timer.C:
		res.err = errors.New("timed out")
	case <-ctx.Done():
		res.err = ctx.Err()
	}
	if res.err != nil {
		closePipes()
		if res.client == nil {
			// The handshake may still finish after the pipes are closed.
			go func() {
				if late := <-started; late.client != nil {
					late.client.Close()
				}
			}()
		}
		return nil, lendFailed(res.err)
	}

	c := &Connection{Target: target, Home: res.home, sftp: res.client, lost: make(chan struct{}),
		closePipes: closePipes, trusted: []uint32{0, l.BaseUID}, trustedGroups: res.groups}
	go func() {
		res.client.Wait()
		close(c.lost)
		c.Close()
	}()
	return c, nil
}

// IsLend reports whether c is a lend from a root shell (SFTP only).
func (c *Connection) IsLend() bool { return c.client == nil }

// Trusted returns the users who may be able to change the folders that a
// lend works in, root and the user of the shell DirHatch started (nil for
// other connections). Others could swap a folder for a link and make root
// change files elsewhere (see vfs.Guard).
func (c *Connection) Trusted() []uint32 { return c.trusted }

// TrustedGroups returns the groups that only trusted users can be in: the
// base user's private group, if the server has one (see privateGroup).
func (c *Connection) TrustedGroups() []uint32 { return c.trustedGroups }

// maxAccountFile limits how much of /etc/passwd or /etc/group is read.
const maxAccountFile = 4 << 20

// accountFiles reads a server's /etc/passwd and /etc/group.
func accountFiles(client *sftp.Client) (passwd, group string, ok bool) {
	read := func(name string) (string, bool) {
		f, err := client.Open(name)
		if err != nil {
			return "", false
		}
		defer func() { _ = f.Close() }()
		b, err := io.ReadAll(io.LimitReader(f, maxAccountFile+1))
		return string(b), err == nil && len(b) <= maxAccountFile
	}
	if passwd, ok = read("/etc/passwd"); !ok {
		return "", "", false
	}
	group, ok = read("/etc/group")
	return passwd, group, ok
}

// Accounts returns the names of the users and groups where c's files are.
// It reads the server's account files each time, because they change.
func (c *Connection) Accounts() accounts.Accounts {
	if c.localLend {
		return accounts.Local{}
	}
	passwd, group, _ := accountFiles(c.sftp)
	return accounts.Parse(passwd, group)
}

// lendGroups reads the server's account files as root and returns the
// private group of uid, if it has one.
func lendGroups(client *sftp.Client, uid uint32) []uint32 {
	passwd, group, ok := accountFiles(client)
	if !ok {
		return nil
	}
	if gid, ok := privateGroup(passwd, group, uid); ok {
		return []uint32{gid}
	}
	return nil
}

// privateGroup returns the primary group of the user uid if only that user
// can be in it: a user private group, which Ubuntu, Debian, and Fedora make
// for each user (with umask 002, the user's folders are group-writable).
// passwd and group are the contents of /etc/passwd and /etc/group. It is
// false unless the files show this for sure: the user is in passwd, their
// primary group is in group once, has the user's name, lists no other
// members, and is no other user's primary group. Groups from other sources
// (LDAP, NIS) are not seen; NIS "+" and "-" lines make it false.
func privateGroup(passwd, group string, uid uint32) (uint32, bool) {
	// records returns the lines of an account file as fields, or false for
	// a line it does not understand.
	records := func(text string) ([][]string, bool) {
		var out [][]string
		for line := range strings.Lines(text) {
			line = strings.TrimRight(line, "\r\n")
			if line == "" || line[0] == '#' {
				continue
			}
			f := strings.Split(line, ":")
			if line[0] == '+' || line[0] == '-' || len(f) < 4 {
				return nil, false
			}
			out = append(out, f)
		}
		return out, true
	}
	id := func(s string) (uint32, bool) {
		n, err := strconv.ParseUint(s, 10, 32)
		return uint32(n), err == nil
	}
	users, ok := records(passwd)
	if !ok {
		return 0, false
	}
	groups, ok := records(group)
	if !ok {
		return 0, false
	}

	type user struct {
		name     string
		uid, gid uint32
	}
	var all []user
	var me user
	found := false
	for _, f := range users {
		u, ok1 := id(f[2])
		g, ok2 := id(f[3])
		if !ok1 || !ok2 {
			return 0, false
		}
		all = append(all, user{f[0], u, g})
		if u == uid {
			if found {
				return 0, false
			}
			me, found = all[len(all)-1], true
		}
	}
	if !found || me.gid == 0 {
		return 0, false
	}
	for _, u := range all {
		if u.uid != uid && u.gid == me.gid {
			return 0, false
		}
	}
	matches := 0
	for _, f := range groups {
		g, ok := id(f[2])
		if !ok {
			return 0, false
		}
		if g != me.gid {
			continue
		}
		matches++
		if f[0] != me.name {
			return 0, false
		}
		if f[3] == "" {
			continue
		}
		for member := range strings.SplitSeq(f[3], ",") {
			if member != me.name {
				return 0, false
			}
		}
	}
	return me.gid, matches == 1
}

func sftpUID(info fs.FileInfo) (uint32, bool) {
	if st, ok := info.Sys().(*sftp.FileStat); ok {
		return st.UID, true
	}
	return 0, false
}
