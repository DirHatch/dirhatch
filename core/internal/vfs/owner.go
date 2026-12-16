// SPDX-License-Identifier: MPL-2.0

package vfs

import (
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
