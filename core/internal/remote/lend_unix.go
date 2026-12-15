// SPDX-License-Identifier: MPL-2.0

//go:build !windows

package remote

import (
	"io/fs"
	"os"
	"syscall"
)

// errNoReader: a pipe opened for writing without waiting has no reader yet.
var errNoReader = syscall.ENXIO

func openPipeNonblock(name string) (*os.File, error) {
	return os.OpenFile(name, os.O_WRONLY|syscall.O_NONBLOCK, 0)
}

func localUID(info fs.FileInfo) (uint32, bool) {
	if st, ok := info.Sys().(*syscall.Stat_t); ok {
		return st.Uid, true
	}
	return 0, false
}
