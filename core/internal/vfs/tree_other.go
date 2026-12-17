// SPDX-License-Identifier: MPL-2.0

//go:build !unix

package vfs

// NewTree returns the local disk for a job that starts in anchors. Here
// (Windows) paths are used as they are; see tree_unix.go.
func NewTree(anchors ...string) (fsys FS, close func()) {
	return Local{}, func() {}
}
