// SPDX-License-Identifier: MPL-2.0

//go:build unix

package vfs

import (
	"fmt"
	"io/fs"
	"syscall"
)

func osOwner(info fs.FileInfo) (uid, gid uint32, ok bool) {
	if st, isStat := info.Sys().(*syscall.Stat_t); isStat {
		return st.Uid, st.Gid, true
	}
	return 0, 0, false
}

func osLinks(_ FS, _ string, info fs.FileInfo) (uint64, bool) {
	if st, isStat := info.Sys().(*syscall.Stat_t); isStat {
		return uint64(st.Nlink), true
	}
	return 0, false
}

func osFileKey(info fs.FileInfo) (string, bool) {
	if st, isStat := info.Sys().(*syscall.Stat_t); isStat {
		return fmt.Sprintf("%d:%d", st.Dev, st.Ino), true
	}
	return "", false
}

// noFollow makes opening a link at the end of a path fail.
const noFollow = syscall.O_NOFOLLOW
