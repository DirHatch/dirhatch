// SPDX-License-Identifier: MPL-2.0

//go:build !unix

package vfs

import "io/fs"

func osOwner(fs.FileInfo) (uid, gid uint32, ok bool) { return 0, 0, false }

func osLinks(fs.FileInfo) (uint64, bool) { return 0, false }
