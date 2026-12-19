// SPDX-License-Identifier: MPL-2.0

package remote

import (
	"bufio"
	"context"
	"crypto/rand"
	"encoding/binary"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"regexp"
	"strconv"
	"strings"
	"sync"
	"time"

	"golang.org/x/crypto/ssh"

	"github.com/DirHatch/dirhatch/core/internal/terminal"
	"github.com/DirHatch/dirhatch/core/internal/vfs"
)

// ServerCopier copies files on c's server, so that a copy between two
// folders there does not send the data here and back (vfs.Copier). It uses
// the SFTP extension "copy-data" (OpenSSH 9.0 and newer) on an SFTP channel
// of its own, or else dd in a shell there. It copies one file at a time;
// Close it when the copy ends.
type ServerCopier struct {
	c       *Connection
	started bool
	data    *copyChannel // nil: the server has no copy-data
	shell   *copyShell   // nil: not needed, or no usable shell
}

var _ vfs.Copier = (*ServerCopier)(nil)

// ServerCopier returns a copier for c's server, or nil for a lend: a root
// panel has only its one SFTP channel.
func (c *Connection) ServerCopier() *ServerCopier {
	if c.IsLend() {
		return nil
	}
	return &ServerCopier{c: c}
}

// copyChunk is how much one request copies; progress, pausing, and
// cancelling happen between requests. A multiple of ddBlock.
var copyChunk int64 = 32 << 20

const (
	// ddBlock is dd's block size.
	ddBlock = 64 << 10
	// copyStartTimeout limits starting the channel or the shell.
	copyStartTimeout = 10 * time.Second
	// cancelGrace is how long a cancelled copy waits for the running dd.
	cancelGrace = 5 * time.Second
)

// CopyFile implements vfs.Copier.
func (s *ServerCopier) CopyFile(ctx context.Context, src, dst string, info fs.FileInfo,
	progress func(int64) error) error {
	if !s.started {
		s.started = true
		if s.data = s.c.openCopyChannel(ctx); s.data == nil {
			s.shell = s.c.openCopyShell(ctx, src)
		}
	}
	switch {
	case s.data != nil:
		return s.data.copyFile(ctx, src, dst, info.Mode().Perm(), progress)
	case s.shell != nil:
		return s.shell.copyFile(ctx, src, dst, info, progress)
	}
	return errors.ErrUnsupported
}

// Close ends the channel or shell.
func (s *ServerCopier) Close() {
	if s.data != nil {
		s.data.close()
	}
	if s.shell != nil {
		s.shell.close()
	}
}

// failedCopy removes dst after the channel or shell broke, or the copy was
// cancelled, and returns the error to report: errors.ErrUnsupported if the
// connection still works, so that the copy goes on through this computer.
func (c *Connection) failedCopy(ctx context.Context, err error, dst string) error {
	_ = c.sftp.Remove(dst)
	if ctx.Err() != nil || c.Lost() {
		return err
	}
	return errors.ErrUnsupported
}

// SFTP version 3 (draft-ietf-secsh-filexfer-02) with the extension
// "copy-data" (draft-ietf-secsh-filexfer-extensions-00): the server copies
// between two files it has open.
const (
	fxpInit     = 1
	fxpVersion  = 2
	fxpOpen     = 3
	fxpClose    = 4
	fxpFstat    = 8
	fxpFsetstat = 10
	fxpStatus   = 101
	fxpHandle   = 102
	fxpAttrs    = 105
	fxpExtended = 200

	fxfRead  = 0x01
	fxfWrite = 0x02
	fxfCreat = 0x08
	fxfExcl  = 0x20

	attrSize        = 0x01
	attrUIDGID      = 0x02
	attrPermissions = 0x04

	fxOK               = 0
	fxEOF              = 1
	fxNoSuchFile       = 2
	fxPermissionDenied = 3
	fxOpUnsupported    = 8

	// maxReply limits a reply; the replies used here are small.
	maxReply = 256 << 10
)

var errChannelBroken = errors.New("the SFTP channel for copying on the server ended")

// copyChannel is an SFTP channel used only for copy-data, so that long
// copies do not hold up the panels' SFTP requests.
type copyChannel struct {
	c         *Connection
	in        io.WriteCloser
	closeConn func()
	replies   chan sftpReply
	done      chan struct{} // closed when no more replies come
	closed    chan struct{}
	closeOnce sync.Once
	nextID    uint32
	broken    bool
}

type sftpReply struct {
	typ  byte
	id   uint32
	data []byte // after the ID (VERSION has none)
}

// openCopyChannel starts an SFTP channel and returns it if the server has
// copy-data, or else nil.
func (c *Connection) openCopyChannel(ctx context.Context) *copyChannel {
	session, err := c.client.NewSession()
	if err != nil {
		return nil
	}
	in, err1 := session.StdinPipe()
	out, err2 := session.StdoutPipe()
	if err1 != nil || err2 != nil || session.RequestSubsystem("sftp") != nil {
		_ = session.Close()
		return nil
	}
	return c.startCopyChannel(ctx, in, out, func() { _ = session.Close() })
}

// startCopyChannel starts SFTP on in and out, and returns the channel if
// the server has copy-data, or else nil. closeConn ends the stream.
func (c *Connection) startCopyChannel(ctx context.Context, in io.WriteCloser, out io.Reader,
	closeConn func()) *copyChannel {
	ch := &copyChannel{c: c, in: in, closeConn: closeConn, replies: make(chan sftpReply),
		done: make(chan struct{}), closed: make(chan struct{})}
	go ch.read(out)

	ctx, cancel := context.WithTimeout(ctx, copyStartTimeout)
	defer cancel()
	init := binary.BigEndian.AppendUint32(nil, 5)
	init = append(init, fxpInit)
	init = binary.BigEndian.AppendUint32(init, 3)
	ok := false
	if _, err := in.Write(init); err == nil {
		select {
		case r := <-ch.replies:
			ok = r.typ == fxpVersion && hasCopyData(r.data)
		case <-ch.done:
		case <-ctx.Done():
		}
	}
	if !ok {
		ch.close()
		return nil
	}
	return ch
}

// hasCopyData reads a VERSION reply: the version, then pairs of extension
// names and data.
func hasCopyData(data []byte) bool {
	d := sftpData{b: data}
	d.u32()
	for len(d.b) > 0 && !d.bad {
		name := d.str()
		d.str()
		if name == "copy-data" && !d.bad {
			return true
		}
	}
	return false
}

func (ch *copyChannel) read(out io.Reader) {
	defer close(ch.done)
	r := bufio.NewReader(out)
	var size [4]byte
	for {
		if _, err := io.ReadFull(r, size[:]); err != nil {
			return
		}
		n := binary.BigEndian.Uint32(size[:])
		if n < 1 || n > maxReply {
			return
		}
		body := make([]byte, n)
		if _, err := io.ReadFull(r, body); err != nil {
			return
		}
		reply := sftpReply{typ: body[0], data: body[1:]}
		if reply.typ != fxpVersion {
			if len(reply.data) < 4 {
				return
			}
			reply.id, reply.data = binary.BigEndian.Uint32(reply.data), reply.data[4:]
		}
		select {
		case ch.replies <- reply:
		case <-ch.closed:
			return
		}
	}
}

func (ch *copyChannel) close() {
	ch.broken = true
	ch.closeOnce.Do(func() {
		close(ch.closed)
		_ = ch.in.Close()
		ch.closeConn()
	})
}

type sftpRequest struct {
	id  uint32
	buf []byte // the packet without its length
}

func (ch *copyChannel) request(typ byte) *sftpRequest {
	ch.nextID++
	r := &sftpRequest{id: ch.nextID, buf: make([]byte, 0, 128)}
	r.buf = append(r.buf, typ)
	return r.u32(ch.nextID)
}

func (r *sftpRequest) u32(v uint32) *sftpRequest {
	r.buf = binary.BigEndian.AppendUint32(r.buf, v)
	return r
}

// i64 adds an offset or a length (uint64 on the wire; never negative here).
func (r *sftpRequest) i64(v int64) *sftpRequest {
	r.buf, _ = binary.Append(r.buf, binary.BigEndian, v)
	return r
}

// str adds a string: its length, then its bytes, as in SSH.
func (r *sftpRequest) str(s string) *sftpRequest {
	r.buf = append(r.buf, ssh.Marshal(struct{ S string }{s})...)
	return r
}

// call sends requests at once and waits for all their replies (returned in
// the order of the requests). If it fails, the channel is not used again.
func (ch *copyChannel) call(ctx context.Context, requests ...*sftpRequest) ([]sftpReply, error) {
	if ch.broken {
		return nil, errChannelBroken
	}
	var packets []byte
	for _, r := range requests {
		// A packet is its length, then its bytes, like an SSH string.
		packets = append(packets, ssh.Marshal(struct{ P []byte }{r.buf})...)
	}
	if _, err := ch.in.Write(packets); err != nil {
		ch.close()
		return nil, errChannelBroken
	}
	replies := make([]sftpReply, len(requests))
	for got := 0; got < len(requests); {
		select {
		case r := <-ch.replies:
			i := 0
			for i < len(requests) && (requests[i].id != r.id || replies[i].typ != 0) {
				i++
			}
			if i == len(requests) || r.typ == 0 {
				ch.close()
				return nil, errChannelBroken
			}
			replies[i] = r
			got++
		case <-ch.done:
			ch.close()
			return nil, errChannelBroken
		case <-ctx.Done():
			ch.close()
			return nil, ctx.Err()
		}
	}
	return replies, nil
}

// closeHandles closes the handles that are not empty, ignoring errors.
func (ch *copyChannel) closeHandles(ctx context.Context, handles ...string) {
	var requests []*sftpRequest
	for _, h := range handles {
		if h != "" {
			requests = append(requests, ch.request(fxpClose).str(h))
		}
	}
	if len(requests) > 0 {
		_, _ = ch.call(ctx, requests...)
	}
}

func (ch *copyChannel) copyFile(ctx context.Context, src, dst string, perm fs.FileMode,
	progress func(int64) error) error {
	// The new file gets at most perm (and the owner can write it) at once,
	// less the server's umask; the exact mode is set at the end.
	replies, err := ch.call(ctx,
		ch.request(fxpOpen).str(src).u32(fxfRead).u32(0),
		ch.request(fxpOpen).str(dst).u32(fxfWrite|fxfCreat|fxfExcl).u32(attrPermissions).u32(uint32(perm|0o600)))
	if err != nil {
		return ch.c.failedCopy(ctx, err, dst)
	}
	hs, srcErr := replies[0].handle("open", src)
	hd, dstErr := replies[1].handle("create", dst)
	if srcErr != nil || dstErr != nil {
		ch.closeHandles(ctx, hs, hd)
		if hd != "" {
			_ = ch.c.sftp.Remove(dst)
		}
		if srcErr != nil {
			return srcErr
		}
		return dstErr
	}
	fail := func(err error) error {
		if ch.broken {
			return ch.c.failedCopy(ctx, err, dst)
		}
		ch.closeHandles(ctx, hs, hd)
		_ = ch.c.sftp.Remove(dst)
		return err
	}

	// A server that ignores the mode asked for may have made the file
	// readable by others, who could open it before the mode is fixed: then
	// it is copied through this computer, which writes it privately. But
	// where the mode cannot be changed at all (NTFS or FAT mounted with
	// fmask, some CIFS mounts), every file has it, also the finished copy,
	// so the copy stays on the server.
	want := perm | 0o600
	replies, err = ch.call(ctx, ch.request(fxpFstat).str(hd))
	if err != nil {
		return fail(err)
	}
	if _, mode, ok := replies[0].attrs(); !ok {
		return fail(errors.ErrUnsupported)
	} else if mode&^want != 0 {
		replies, err = ch.call(ctx,
			ch.request(fxpFsetstat).str(hd).u32(attrPermissions).u32(uint32(want)),
			ch.request(fxpFstat).str(hd))
		if err != nil {
			return fail(err)
		}
		if _, after, ok := replies[1].attrs(); !ok || after != mode {
			return fail(errors.ErrUnsupported)
		}
	}

	var copied int64
	for {
		replies, err = ch.call(ctx, ch.request(fxpExtended).str("copy-data").
			str(hs).i64(copied).i64(copyChunk).str(hd).i64(copied))
		if err != nil {
			return fail(err)
		}
		code, ok := replies[0].status()
		if !ok || code != fxOK && code != fxEOF {
			return fail(replies[0].err("copy", src))
		}
		// The status does not tell how much was copied: OpenSSH answers OK
		// when the source ends in the request's last 64 KiB, other servers
		// always. The new file's size does.
		replies, err = ch.call(ctx, ch.request(fxpFstat).str(hd))
		if err != nil {
			return fail(err)
		}
		size, _, ok := replies[0].attrs()
		if !ok || size < copied {
			return fail(&fs.PathError{Op: "copy", Path: src, Err: errors.New("the server reported a wrong size")})
		}
		n := size - copied
		if n > 0 {
			copied = size
			if err := progress(n); err != nil {
				return fail(err)
			}
		}
		if code == fxEOF || n < copyChunk {
			break
		}
	}

	replies, err = ch.call(ctx,
		ch.request(fxpFsetstat).str(hd).u32(attrPermissions).u32(uint32(perm)),
		ch.request(fxpClose).str(hd),
		ch.request(fxpClose).str(hs))
	if err != nil {
		return ch.c.failedCopy(ctx, err, dst)
	}
	if err := replies[1].err("close", dst); err != nil {
		_ = ch.c.sftp.Remove(dst)
		return err
	}
	if replies[0].err("chmod", dst) != nil {
		_ = ch.c.sftp.Chmod(dst, perm)
	}
	return nil
}

// sftpData reads the fields of a reply.
type sftpData struct {
	b   []byte
	bad bool
}

func (d *sftpData) u32() uint32 {
	if len(d.b) < 4 {
		d.bad = true
		return 0
	}
	v := binary.BigEndian.Uint32(d.b)
	d.b = d.b[4:]
	return v
}

// i64 reads a size (uint64 on the wire); a size of 2^63 or more is negative.
func (d *sftpData) i64() int64 {
	var v int64
	n, err := binary.Decode(d.b, binary.BigEndian, &v)
	if err != nil {
		d.bad = true
		return 0
	}
	d.b = d.b[n:]
	return v
}

func (d *sftpData) str() string {
	n := d.u32()
	if uint64(n) > uint64(len(d.b)) {
		d.bad = true
		return ""
	}
	s := string(d.b[:n])
	d.b = d.b[n:]
	return s
}

// handle returns the handle in the reply to an OPEN.
func (r sftpReply) handle(op, path string) (string, error) {
	if r.typ == fxpHandle {
		d := sftpData{b: r.data}
		if h := d.str(); !d.bad && h != "" {
			return h, nil
		}
	}
	if err := r.err(op, path); err != nil {
		return "", err
	}
	return "", &fs.PathError{Op: op, Path: path, Err: errors.New("unexpected SFTP reply")}
}

// status returns the code of a STATUS reply.
func (r sftpReply) status() (uint32, bool) {
	if r.typ != fxpStatus {
		return 0, false
	}
	d := sftpData{b: r.data}
	code := d.u32()
	return code, !d.bad
}

// err returns the error in a reply: nil for an OK status.
func (r sftpReply) err(op, path string) error {
	code, ok := r.status()
	if ok && code == fxOK {
		return nil
	}
	var err error
	switch {
	case !ok:
		err = errors.New("unexpected SFTP reply")
	case code == fxNoSuchFile:
		err = fs.ErrNotExist
	case code == fxPermissionDenied:
		err = fs.ErrPermission
	case code == fxOpUnsupported:
		err = errors.ErrUnsupported
	default:
		d := sftpData{b: r.data[4:]}
		if msg := d.str(); msg != "" && !d.bad {
			err = errors.New(msg)
		} else {
			err = fmt.Errorf("SFTP status %d", code)
		}
	}
	return &fs.PathError{Op: op, Path: path, Err: err}
}

// attrs returns the size and permissions in an ATTRS reply.
func (r sftpReply) attrs() (int64, fs.FileMode, bool) {
	if r.typ != fxpAttrs {
		return 0, 0, false
	}
	d := sftpData{b: r.data}
	flags := d.u32()
	if flags&attrSize == 0 || flags&attrPermissions == 0 {
		return 0, 0, false
	}
	size := d.i64()
	if flags&attrUIDGID != 0 {
		d.u32()
		d.u32()
	}
	mode := fs.FileMode(d.u32()) & fs.ModePerm
	return size, mode, !d.bad && size >= 0
}

var errShellBroken = errors.New("the shell for copying on the server ended")

// copyShell copies with dd in sh on the server, for servers without
// copy-data. Commands go to sh's input one at a time; each one ends with
// a line with a random token and its exit status.
type copyShell struct {
	c         *Connection
	session   *ssh.Session
	in        io.WriteCloser
	lines     chan string
	done      chan struct{} // closed when sh's output ends
	closed    chan struct{}
	closeOnce sync.Once
	token     string
	broken    bool
}

// openCopyShell starts sh on the server, or returns nil. probe is a file
// that SFTP sees: sh must see it too (the same files at the same paths).
func (c *Connection) openCopyShell(ctx context.Context, probe string) *copyShell {
	session, err := c.client.NewSession()
	if err != nil {
		return nil
	}
	in, err1 := session.StdinPipe()
	out, err2 := session.StdoutPipe()
	// The login shell starts sh, which reads commands from its input.
	if err1 != nil || err2 != nil || session.Start("sh") != nil {
		_ = session.Close()
		return nil
	}
	token := make([]byte, 16)
	rand.Read(token)
	sh := &copyShell{c: c, session: session, in: in, lines: make(chan string),
		done: make(chan struct{}), closed: make(chan struct{}), token: hex.EncodeToString(token)}
	go sh.read(out)

	ctx, cancel := context.WithTimeout(ctx, copyStartTimeout)
	defer cancel()
	// New files can be opened only by the user until their mode is set
	// after copying, and > never writes to an existing file (set -C).
	status, _, err := sh.run(ctx, "exec 2>&1; umask 077; set -C; test -f "+terminal.ShellQuote(probe), 0)
	if err != nil || status != 0 {
		sh.close()
		return nil
	}
	return sh
}

func (sh *copyShell) read(out io.Reader) {
	defer close(sh.done)
	scanner := bufio.NewScanner(out)
	for scanner.Scan() {
		select {
		case sh.lines <- scanner.Text():
		case <-sh.closed:
			return
		}
	}
}

func (sh *copyShell) close() {
	sh.broken = true
	sh.closeOnce.Do(func() {
		close(sh.closed)
		_ = sh.in.Close()
		_ = sh.session.Close()
	})
}

// run runs command in sh and returns its exit status and last lines of
// output. When ctx ends, it waits up to grace for the command to finish.
func (sh *copyShell) run(ctx context.Context, command string, grace time.Duration) (int, []string, error) {
	if sh.broken {
		return 0, nil, errShellBroken
	}
	if _, err := io.WriteString(sh.in, command+"\necho \""+sh.token+" $?\"\n"); err != nil {
		sh.close()
		return 0, nil, errShellBroken
	}
	var out []string
	stop := ctx.Done()
	var timeout <-chan time.Time
	for {
		select {
		case line := <-sh.lines:
			rest, ok := strings.CutPrefix(line, sh.token+" ")
			if !ok {
				if out = append(out, line); len(out) > 20 {
					out = out[1:]
				}
				continue
			}
			status, err := strconv.Atoi(rest)
			if err != nil {
				sh.close()
				return 0, nil, errShellBroken
			}
			return status, out, ctx.Err()
		case <-sh.done:
			sh.close()
			return 0, nil, errShellBroken
		case <-stop:
			stop, timeout = nil, time.After(grace)
		case <-timeout:
			sh.close()
			return 0, nil, ctx.Err()
		}
	}
}

// copyFile opens src and dst once, as 4 and 3 in sh, and reads, writes,
// and sets the mode only through them: another user who can change the
// folder cannot make it write to another file by swapping dst for a link.
func (sh *copyShell) copyFile(ctx context.Context, src, dst string, info fs.FileInfo,
	progress func(int64) error) error {
	// command: a failed redirection of the special built-in exec would end sh.
	status, out, err := sh.run(ctx, "command exec 4<"+terminal.ShellQuote(src)+
		" && command exec 3>"+terminal.ShellQuote(dst), cancelGrace)
	if err != nil {
		return sh.c.failedCopy(ctx, err, dst)
	}
	if status != 0 {
		sh.closeFiles(ctx)
		return shellError("opening "+src+" and "+dst, status, out)
	}
	fail := func(err error) error {
		sh.closeFiles(ctx)
		_ = sh.c.sftp.Remove(dst)
		return err
	}

	var copied int64
	for {
		// Each dd goes on where the last one stopped in both files.
		status, out, err := sh.run(ctx, fmt.Sprintf("dd bs=%d count=%d <&4 >&3", ddBlock, copyChunk/ddBlock), cancelGrace)
		if err != nil {
			return sh.c.failedCopy(ctx, err, dst)
		}
		if status != 0 {
			return fail(shellError("copying "+src, status, out))
		}
		written, err := sh.c.sftp.Lstat(dst)
		if err != nil {
			return fail(err)
		}
		n := written.Size() - copied
		if n < 0 || !written.Mode().IsRegular() {
			return fail(fmt.Errorf("%s changed while copying", dst))
		}
		if n == 0 {
			break
		}
		copied += n
		if err := progress(n); err != nil {
			return fail(err)
		}
		// Less than a chunk is the end, unless dd read less in the middle
		// (some network file systems do): then the next dd goes on.
		if n < copyChunk && copied >= info.Size() {
			break
		}
	}

	status, _, err = sh.run(ctx, fmt.Sprintf("chmod %o /dev/fd/3; s=$?; exec 3>&- 4<&-; test $s = 0",
		info.Mode().Perm()), cancelGrace)
	if err != nil {
		return sh.c.failedCopy(ctx, err, dst)
	}
	if status != 0 {
		// The mode cannot be set through the open file here: copy through
		// this computer, which can.
		_ = sh.c.sftp.Remove(dst)
		return errors.ErrUnsupported
	}
	return nil
}

// closeFiles closes the files that copyFile opened in sh.
func (sh *copyShell) closeFiles(ctx context.Context) {
	_, _, _ = sh.run(ctx, "exec 3>&- 4<&-", cancelGrace)
}

// ddStats matches the counts that dd prints.
var ddStats = regexp.MustCompile(`^\d+\+\d+ records (in|out)$|^\d+ bytes`)

func shellError(what string, status int, out []string) error {
	var lines []string
	for _, line := range out {
		if line = strings.TrimSpace(line); line != "" && !ddStats.MatchString(line) {
			lines = append(lines, line)
		}
	}
	if len(lines) == 0 {
		return fmt.Errorf("%s on the server failed with exit code %d", what, status)
	}
	return errors.New(strings.Join(lines, "\n"))
}
