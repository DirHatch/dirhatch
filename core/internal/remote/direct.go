// SPDX-License-Identifier: MPL-2.0

package remote

import (
	"bufio"
	"context"
	"crypto/rand"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"path"
	"regexp"
	"strconv"
	"strings"
	"sync"
	"time"

	"golang.org/x/crypto/ssh"
	"golang.org/x/crypto/ssh/knownhosts"

	"github.com/DirHatch/dirhatch/core/internal/terminal"
	"github.com/DirHatch/dirhatch/core/internal/transfer"
)

// CodeDirectFailed is the error code of a direct copy that could not run.
const CodeDirectFailed = "direct_failed"

// DirectOptions describes a copy run on the source server.
type DirectOptions struct {
	SrcDir string
	Names  []string
	// Dest is a folder to copy into or, for one entry, its new name (as in
	// transfer.Options).
	Dest string
	Move bool
	// Tool forces "rsync" or "scp"; "" uses rsync when both servers have it.
	Tool     string
	Ask      func(ctx context.Context, q transfer.Question) (transfer.Answer, error)
	Progress func(transfer.Progress)
}

func directError(format string, args ...any) error {
	return &transfer.Error{Code: CodeDirectFailed, Err: fmt.Errorf(format, args...)}
}

// DirectCopy copies from c's server to dst's server without the data
// passing through this computer: it runs rsync (or scp) on c's server. That
// server logs in to dst with the local SSH agent, forwarded for this copy
// only, and checks dst's host key against the one this connection
// verified (a temporary known_hosts file; the server's own files are not
// changed).
func (c *Connection) DirectCopy(ctx context.Context, dst *Connection, o DirectOptions) (transfer.Result, error) {
	var result transfer.Result
	from, to := c.Target.Label(), dst.Target.Label()
	if c.IsLend() || dst.IsLend() {
		return result, directError("a direct copy is not possible from or to a root panel")
	}
	if dst.hostKey == nil {
		return result, directError("the host key of %s is not known", to)
	}
	if len(dst.Target.ProxyJump) > 0 {
		return result, directError("%s is reached through a jump host (ProxyJump), so %s cannot connect to it directly", to, from)
	}
	if agentConn := dialAgent(c.agentAddress()); agentConn == nil {
		return result, directError("a direct copy needs a running SSH agent (ssh-agent) holding a key that %s accepts, because %s logs in to %s with it", to, from, to)
	} else {
		agentConn.Close()
	}
	for _, name := range o.Names {
		if err := checkName(name); err != nil {
			return result, &transfer.Error{Code: transfer.CodeInvalidName, Err: err}
		}
	}
	// The command runs in the user's login shell there.
	if !terminal.QuotesKnown(c.loginShell(ctx)) {
		return result, directError("DirHatch cannot quote names for the login shell on %s. A direct copy needs "+
			"sh, bash, zsh, ksh, or fish as the login shell there.", from)
	}

	tool, scpSFTP, err := c.directTool(ctx, dst, o.Tool)
	if err != nil {
		return result, err
	}
	// The old scp protocol gives the destination to the login shell there.
	if tool == "scp" && !scpSFTP && !terminal.QuotesKnown(dst.loginShell(ctx)) {
		return result, directError("scp on %s uses the old protocol, which gives the destination folder to "+
			"the login shell on %s, and DirHatch cannot quote names for that shell. Install rsync 3.1 or "+
			"newer on both servers, or OpenSSH 8.7 or newer on %s.", from, to, from)
	}

	// Where each entry goes, as for any copy.
	srcDir, dest := c.Resolve(o.SrcDir, ""), dst.Resolve(o.Dest, "")
	destDir, rename := dest, ""
	info, err := dst.sftp.Stat(dest)
	switch {
	case err == nil && info.IsDir():
	case len(o.Names) == 1 && (err == nil || errors.Is(err, fs.ErrNotExist)):
		destDir, rename = path.Dir(dest), path.Base(dest)
	case err == nil:
		return result, &transfer.Error{Code: transfer.CodeNotFolder, Err: fmt.Errorf("%s is not a folder", dest)}
	case errors.Is(err, fs.ErrNotExist):
		if err := transfer.MakeDir(dst.FS(), dest); err != nil {
			return result, err
		}
	default:
		return result, &transfer.Error{Code: transfer.CodeFailed, Err: err}
	}

	// Existing entries: one answer for the whole copy.
	var flags []string
	for _, name := range o.Names {
		target := path.Join(destDir, name)
		if rename != "" {
			target = path.Join(destDir, rename)
		}
		existing, err := dst.sftp.Lstat(target)
		if err != nil {
			continue
		}
		srcInfo, err := c.sftp.Lstat(path.Join(srcDir, name))
		if err != nil {
			return result, &transfer.Error{Code: transfer.CodeFailed, Err: err}
		}
		answer, err := o.Ask(ctx, transfer.Question{
			Kind: transfer.Exists, Src: path.Join(srcDir, name), Dst: target,
			SrcInfo: srcInfo, DstInfo: existing, Direct: true, OverwriteOnly: tool == "scp",
		})
		if err != nil {
			return result, &transfer.Error{Code: transfer.CodeCancelled, Err: errors.New("cancelled")}
		}
		switch {
		case answer.Action == transfer.Overwrite:
		case answer.Action == transfer.Skip && tool == "rsync":
			flags = append(flags, "--ignore-existing")
		case answer.Action == transfer.OverwriteIfNewer && tool == "rsync":
			flags = append(flags, "--update")
		default:
			return result, &transfer.Error{Code: transfer.CodeCancelled, Err: errors.New("cancelled")}
		}
		break
	}

	p := &directProgress{report: o.Progress,
		progress: transfer.Progress{Scanning: true, Direct: true, Method: tool}}
	p.send(true)
	for _, name := range o.Names {
		walker := c.sftp.Walk(path.Join(srcDir, name))
		for walker.Step() {
			if err := ctx.Err(); err != nil {
				return result, &transfer.Error{Code: transfer.CodeCancelled, Err: errors.New("cancelled")}
			}
			if walker.Err() != nil || walker.Stat().IsDir() {
				continue
			}
			p.progress.FilesTotal++
			if walker.Stat().Mode().IsRegular() {
				p.progress.BytesTotal += walker.Stat().Size()
			}
		}
	}
	p.progress.Scanning = false
	p.send(true)

	knownHosts, cleanup, err := c.pinHostKey(dst)
	if err != nil {
		return result, directError("could not prepare %s: %v", from, err)
	}
	defer cleanup()

	command := directCommand(tool, scpSFTP, srcDir, o.Names, rename != "", destDir, rename, flags, o.Move,
		dst.Target, knownHosts, func(name string) bool {
			info, err := c.sftp.Lstat(path.Join(srcDir, name))
			return err == nil && info.IsDir()
		})
	tail, err := c.runDirect(ctx, command, tool, srcDir, p)
	if ctx.Err() != nil {
		return result, &transfer.Error{Code: transfer.CodeCancelled, Err: errors.New("cancelled")}
	}
	if err != nil {
		var te *transfer.Error
		if c.Lost() || dst.Lost() || errors.As(err, &te) {
			return result, err
		}
		return result, explainDirect(tool, from, to, dst.Target, tail, err)
	}

	p.mu.Lock()
	defer p.mu.Unlock()
	if tool == "scp" || p.progress.FilesDone > p.progress.FilesTotal {
		p.progress.FilesDone = p.progress.FilesTotal
	}
	if len(flags) == 0 {
		p.progress.BytesDone = p.progress.BytesTotal
	}
	p.progress.Current = ""
	p.send(true)
	result.Files, result.Bytes = p.progress.FilesDone, p.progress.BytesDone

	if o.Move {
		if tool == "rsync" {
			// rsync removed the copied files; remove the folders now empty.
			for _, name := range o.Names {
				c.removeEmptyDirs(path.Join(srcDir, name))
			}
		} else {
			if _, err := transfer.Remove(ctx, transfer.Options{
				Src: c.FS(), SrcDir: srcDir, Names: o.Names, Ask: o.Ask,
			}); err != nil {
				return result, err
			}
		}
	}
	return result, nil
}

// directTool picks rsync or scp. scpSFTP: scp there can use SFTP (scp -s).
func (c *Connection) directTool(ctx context.Context, dst *Connection, want string) (tool string, scpSFTP bool, err error) {
	out, err := c.output(ctx, `command -v rsync >/dev/null 2>&1 && rsync --version 2>/dev/null | head -n 1; echo "|"; command -v scp >/dev/null 2>&1 && echo scp; echo "|"; ssh -V 2>&1 || true`)
	if err != nil {
		return "", false, directError("could not run commands on %s: %v", c.Target.Label(), err)
	}
	before, after, _ := strings.Cut(out, "|")
	scpFound, sshVersion, _ := strings.Cut(after, "|")
	rsyncHere := recentRsync(before)
	scpHere := strings.Contains(scpFound, "scp")
	scpSFTP = scpHasSFTP(sshVersion)
	rsyncThere := false
	if rsyncHere {
		there, err := dst.output(ctx, `command -v rsync >/dev/null 2>&1 && echo rsync`)
		rsyncThere = err == nil && strings.Contains(there, "rsync")
	}
	switch {
	case want == "rsync" && !(rsyncHere && rsyncThere):
		return "", false, directError("rsync 3.1 or newer is needed on %s, and rsync on %s", c.Target.Label(), dst.Target.Label())
	case want == "scp" && !scpHere:
		return "", false, directError("scp is not installed on %s", c.Target.Label())
	case want != "":
		return want, scpSFTP, nil
	case rsyncHere && rsyncThere:
		return "rsync", false, nil
	case scpHere:
		return "scp", scpSFTP, nil
	}
	return "", false, directError("neither rsync nor scp is installed on %s", c.Target.Label())
}

var rsyncVersion = regexp.MustCompile(`rsync\s+version\s+v?(\d+)\.(\d+)`)

// recentRsync reports whether rsync --version output shows 3.1 or newer
// (--info=progress2). Apple's openrsync does not qualify.
func recentRsync(version string) bool {
	m := rsyncVersion.FindStringSubmatch(version)
	if m == nil {
		return false
	}
	major, _ := strconv.Atoi(m[1])
	minor, _ := strconv.Atoi(m[2])
	return major > 3 || major == 3 && minor >= 1
}

var opensshVersion = regexp.MustCompile(`OpenSSH_(\d+)\.(\d+)`)

// scpHasSFTP reports whether ssh -V output shows OpenSSH 8.7 or newer, whose
// scp has -s (use SFTP instead of the old scp protocol).
func scpHasSFTP(version string) bool {
	m := opensshVersion.FindStringSubmatch(version)
	if m == nil {
		return false
	}
	major, _ := strconv.Atoi(m[1])
	minor, _ := strconv.Atoi(m[2])
	return major > 8 || major == 8 && minor >= 7
}

// output runs a short command on the server.
func (c *Connection) output(ctx context.Context, command string) (string, error) {
	session, err := c.client.NewSession()
	if err != nil {
		return "", err
	}
	defer session.Close()
	type result struct {
		out []byte
		err error
	}
	done := make(chan result, 1)
	go func() {
		out, err := session.Output(command)
		done <- result{out, err}
	}()
	select {
	case r := <-done:
		return string(r.out), r.err
	case <-ctx.Done():
		return "", ctx.Err()
	case <-time.After(20 * time.Second):
		return "", errors.New("no answer")
	}
}

// pinHostKey writes a known_hosts file on c's server with dst's verified
// host key, and returns its path and a function that removes it.
func (c *Connection) pinHostKey(dst *Connection) (string, func(), error) {
	suffix := make([]byte, 6)
	rand.Read(suffix)
	dir := path.Join(c.Home, ".cache", "dirhatch", "direct-"+hex.EncodeToString(suffix))
	if err := c.sftp.MkdirAll(dir); err != nil {
		return "", nil, err
	}
	c.sftp.Chmod(dir, 0o700)
	cleanup := func() { c.sftp.RemoveAll(dir) }
	file := path.Join(dir, "known_hosts")
	f, err := c.sftp.Create(file)
	if err != nil {
		cleanup()
		return "", nil, err
	}
	line := knownhosts.Line([]string{knownhosts.Normalize(dst.Target.Address())}, dst.hostKey) + "\n"
	_, err = f.Write([]byte(line))
	if closeErr := f.Close(); err == nil {
		err = closeErr
	}
	if err != nil {
		cleanup()
		return "", nil, err
	}
	return file, cleanup, nil
}

// directCommand builds the shell command run on the source server.
func directCommand(tool string, scpSFTP bool, srcDir string, names []string, renamed bool, destDir, rename string,
	flags []string, move bool, target Target, knownHosts string, isDir func(string) bool) string {
	sshOptions := []string{
		"-o", "BatchMode=yes",
		"-o", "StrictHostKeyChecking=yes",
		"-o", "UserKnownHostsFile=" + knownHosts,
		"-o", "GlobalKnownHostsFile=/dev/null",
		"-o", "ConnectTimeout=15",
		"-o", "ControlMaster=no",
		"-o", "ControlPath=none",
		"-o", "LogLevel=ERROR",
		"-o", "User=" + target.User,
	}
	host := target.Host
	if strings.Contains(host, ":") {
		host = "[" + host + "]"
	}
	destination := destDir + "/"
	if renamed {
		destination = path.Join(destDir, rename)
	}
	sources := make([]string, len(names))
	for i, name := range names {
		sources[i] = "./" + name
		// rsync copies a folder's contents to a new name with a trailing /.
		if renamed && tool == "rsync" && isDir(name) {
			sources[i] += "/"
		}
	}

	var args []string
	if tool == "rsync" {
		ssh := "ssh " + quoteAll(sshOptions) + " -p " + strconv.Itoa(target.Port)
		args = append([]string{"rsync", "-a", "-s", "--info=progress2", "--out-format=<<%n>>", "-e", ssh}, flags...)
		if move {
			args = append(args, "--remove-source-files")
		}
	} else {
		args = append([]string{"scp", "-r", "-p"}, sshOptions...)
		args = append(args, "-P", strconv.Itoa(target.Port))
		if scpSFTP {
			args = append(args, "-s")
		} else {
			// The old scp protocol gives the path to a shell on the
			// destination, which would run a folder name like "$(command)".
			destination = terminal.ShellQuote(destination)
		}
	}
	args = append(args, "--")
	args = append(args, sources...)
	args = append(args, host+":"+destination)
	return "cd " + terminal.ShellQuote(srcDir) + " && " + quoteAll(args)
}

func quoteAll(args []string) string {
	quoted := make([]string, len(args))
	for i, a := range args {
		quoted[i] = terminal.ShellQuote(a)
	}
	return strings.Join(quoted, " ")
}

// directProgress throttles progress reports.
type directProgress struct {
	mu       sync.Mutex
	report   func(transfer.Progress)
	progress transfer.Progress
	last     time.Time
}

func (p *directProgress) send(force bool) {
	if p.report == nil {
		return
	}
	if !force && time.Since(p.last) < transfer.ProgressInterval {
		return
	}
	p.last = time.Now()
	p.report(p.progress)
}

var (
	// rsync --info=progress2: "  1,234,567  45%  10.50MB/s  0:00:12 (xfr#3, to-chk=2/9)"
	rsyncProgress = regexp.MustCompile(`^\s*([\d,.']+)\s+\d+%\s`)
	// scp: "name   45%   12MB  10.2MB/s   00:05 ETA" (small sizes have no unit)
	scpProgress = regexp.MustCompile(`^(.*?)\s+(\d+)%\s+([\d.]+)([KMGT]?B)?\s`)
)

// runDirect runs command in a pseudo-terminal (so cancelling hangs it up,
// and scp shows its progress) with the agent forwarded, and parses the
// progress. It returns the last lines of other output.
func (c *Connection) runDirect(ctx context.Context, command, tool, srcDir string, p *directProgress) ([]string, error) {
	session, err := c.client.NewSession()
	if err != nil {
		return nil, err
	}
	defer session.Close()
	// The server may use the agent while the copy runs.
	defer c.allowAgent()()
	if err := c.requestAgent(session); err != nil {
		return nil, directError("%s does not allow forwarding the SSH agent: %v", c.Target.Label(), err)
	}
	modes := ssh.TerminalModes{ssh.ECHO: 0, ssh.TTY_OP_ISPEED: 38400, ssh.TTY_OP_OSPEED: 38400}
	if err := session.RequestPty("dumb", 40, 250, modes); err != nil {
		return nil, err
	}
	out, err := session.StdoutPipe()
	if err != nil {
		return nil, err
	}
	if err := session.Start(command); err != nil {
		return nil, err
	}

	var tail []string
	parsed := make(chan struct{})
	go func() {
		defer close(parsed)
		tail = parseDirect(out, tool, srcDir, p)
	}()
	waited := make(chan error, 1)
	go func() { waited <- session.Wait() }()
	select {
	case err = <-waited:
	case <-ctx.Done():
		session.Signal(ssh.SIGINT)
		session.Close()
		select {
		case err = <-waited:
		case <-time.After(5 * time.Second):
		}
	}
	select {
	case <-parsed:
	case <-time.After(2 * time.Second):
	}
	return tail, err
}

func parseDirect(out io.Reader, tool, srcDir string, p *directProgress) []string {
	var tail []string
	var scpFile string
	var scpDone, scpCurrent int64
	scanner := bufio.NewScanner(out)
	scanner.Split(splitLines)
	for scanner.Scan() {
		line := strings.TrimRight(scanner.Text(), " ")
		if line == "" {
			continue
		}
		p.mu.Lock()
		handled := true
		switch {
		case tool == "rsync" && strings.HasPrefix(line, "<<") && strings.HasSuffix(line, ">>"):
			name := strings.TrimSuffix(strings.TrimPrefix(line, "<<"), ">>")
			if !strings.HasSuffix(name, "/") {
				p.progress.FilesDone++
			}
			p.progress.Current = path.Join(srcDir, name)
		case tool == "rsync" && rsyncProgress.MatchString(line):
			digits := strings.NewReplacer(",", "", ".", "", "'", "").Replace(rsyncProgress.FindStringSubmatch(line)[1])
			if n, err := strconv.ParseInt(digits, 10, 64); err == nil {
				p.progress.BytesDone = min(n, p.progress.BytesTotal)
			}
		case tool == "scp" && scpProgress.MatchString(line):
			m := scpProgress.FindStringSubmatch(line)
			name := strings.TrimSpace(m[1])
			if name != scpFile {
				scpDone += scpCurrent
				scpCurrent = 0
				scpFile = name
				p.progress.Current = name
			}
			scpCurrent = scpBytes(m[3], m[4])
			if m[2] == "100" && scpCurrent >= 0 {
				p.progress.FilesDone = min(p.progress.FilesDone+1, p.progress.FilesTotal)
				scpDone += scpCurrent
				scpCurrent = 0
				scpFile = ""
			}
			p.progress.BytesDone = min(scpDone+scpCurrent, p.progress.BytesTotal)
		default:
			handled = false
		}
		if !handled {
			tail = append(tail, line)
			if len(tail) > 20 {
				tail = tail[1:]
			}
		}
		p.send(false)
		p.mu.Unlock()
	}
	return tail
}

func scpBytes(number, unit string) int64 {
	value, _ := strconv.ParseFloat(number, 64)
	scale := map[string]float64{"": 1, "B": 1, "KB": 1 << 10, "MB": 1 << 20, "GB": 1 << 30, "TB": 1 << 40}[unit]
	return int64(value * scale)
}

// splitLines splits at \n and at \r (progress lines rewrite themselves).
func splitLines(data []byte, atEOF bool) (int, []byte, error) {
	for i, b := range data {
		if b == '\n' || b == '\r' {
			return i + 1, data[:i], nil
		}
	}
	if atEOF && len(data) > 0 {
		return len(data), data, nil
	}
	return 0, nil, nil
}

// explainDirect turns the output of a failed rsync or scp into a message.
func explainDirect(tool, from, to string, target Target, tail []string, err error) error {
	text := strings.Join(tail, "\n")
	last := ""
	if len(tail) > 0 {
		last = tail[len(tail)-1]
	}
	contains := func(parts ...string) bool {
		for _, part := range parts {
			if strings.Contains(text, part) {
				return true
			}
		}
		return false
	}
	switch {
	case contains("Permission denied", "Too many authentication failures"):
		return directError("%s could not log in to %s as %s. Add a key that %s accepts to your SSH agent (ssh-add), then try again.", from, to, target.User, to)
	case contains("Host key verification failed", "REMOTE HOST IDENTIFICATION HAS CHANGED"):
		return directError("%s reached a server at %s with a different host key than the one DirHatch verified for %s.", from, target.Address(), to)
	case contains("Could not resolve hostname", "Connection refused", "timed out", "No route to host", "Network is unreachable"):
		return directError("%s cannot reach %s at %s: %s", from, to, target.Address(), last)
	case contains("rsync: command not found", "rsync: not found", "remote command not found"):
		return directError("rsync is not installed on %s.", to)
	}
	var exit *ssh.ExitError
	if errors.As(err, &exit) {
		if text == "" {
			return directError("%s on %s failed with exit code %d.", tool, from, exit.ExitStatus())
		}
		return directError("%s on %s failed with exit code %d:\n%s", tool, from, exit.ExitStatus(), text)
	}
	return directError("%s on %s failed: %v", tool, from, err)
}

// removeEmptyDirs removes p and the folders below it that are empty, after
// a move left only folders behind.
func (c *Connection) removeEmptyDirs(p string) {
	info, err := c.sftp.Lstat(p)
	if err != nil || !info.IsDir() {
		return
	}
	entries, _ := c.sftp.ReadDir(p)
	for _, e := range entries {
		if e.IsDir() && checkName(e.Name()) == nil {
			c.removeEmptyDirs(path.Join(p, e.Name()))
		}
	}
	c.sftp.RemoveDirectory(p)
}
