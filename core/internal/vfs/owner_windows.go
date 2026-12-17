// SPDX-License-Identifier: MPL-2.0

package vfs

import (
	"io/fs"

	"golang.org/x/sys/windows"
)

func osOwner(fs.FileInfo) (uid, gid uint32, ok bool) { return 0, 0, false }

func osFileKey(fs.FileInfo) (string, bool) { return "", false }

// noFollow: Windows has no O_NOFOLLOW.
const noFollow = 0

// osLinks asks Windows for the link count: FileInfo does not have it.
func osLinks(fsys FS, path string, _ fs.FileInfo) (uint64, bool) {
	if _, local := fsys.(Local); !local {
		return 0, false
	}
	name, err := windows.UTF16PtrFromString(path)
	if err != nil {
		return 0, false
	}
	h, err := windows.CreateFile(name, 0,
		windows.FILE_SHARE_READ|windows.FILE_SHARE_WRITE|windows.FILE_SHARE_DELETE, nil,
		windows.OPEN_EXISTING, windows.FILE_FLAG_BACKUP_SEMANTICS, 0)
	if err != nil {
		return 0, false
	}
	defer windows.CloseHandle(h)
	var info windows.ByHandleFileInformation
	if err := windows.GetFileInformationByHandle(h, &info); err != nil {
		return 0, false
	}
	return uint64(info.NumberOfLinks), true
}
