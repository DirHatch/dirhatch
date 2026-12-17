// SPDX-License-Identifier: MPL-2.0

package vfs

import (
	"fmt"
	"io/fs"

	"github.com/pkg/sftp"
)

// Owner returns the user and group IDs of a file from Stat or Lstat, if
// the file system has them.
func Owner(info fs.FileInfo) (uid, gid uint32, ok bool) {
	if st, isSFTP := info.Sys().(*sftp.FileStat); isSFTP {
		return st.UID, st.GID, true
	}
	return osOwner(info)
}

// Links returns the number of hard links to the file at path, with info
// from Stat, if known. SFTP does not report it.
func Links(fsys FS, path string, info fs.FileInfo) (uint64, bool) {
	return osLinks(fsys, path, info)
}

// FileID identifies the file of info, to check later that a path still
// names it: its owner and group, and on this computer (except Windows) its
// device and inode. It is "" if none of these are known.
func FileID(info fs.FileInfo) string {
	id := ""
	if uid, gid, ok := Owner(info); ok {
		id = fmt.Sprintf("%d:%d", uid, gid)
	}
	if key, ok := osFileKey(info); ok {
		id += ":" + key
	}
	return id
}
