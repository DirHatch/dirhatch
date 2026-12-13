// SPDX-License-Identifier: MPL-2.0

//go:build darwin || linux || freebsd || netbsd || openbsd || dragonfly

package terminal

import (
	"os"

	"golang.org/x/sys/unix"
)

// DisableFlowControl turns off XON/XOFF flow control on a terminal. With it
// on, Ctrl+S stops all output until Ctrl+Q: the shell then blocks on its
// next write, which looks like a frozen terminal and stops panel sync.
// Without it, Ctrl+S reaches the program (forward history search in bash).
func DisableFlowControl(tty *os.File) error {
	fd := int(tty.Fd())
	t, err := unix.IoctlGetTermios(fd, ioctlGetTermios)
	if err != nil {
		return err
	}
	t.Iflag &^= unix.IXON
	return unix.IoctlSetTermios(fd, ioctlSetTermios, t)
}
