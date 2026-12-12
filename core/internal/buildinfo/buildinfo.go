// SPDX-License-Identifier: MPL-2.0

// Package buildinfo holds values that the build sets at link time with
// -ldflags "-X github.com/DirHatch/dirhatch/core/internal/buildinfo.Version=..."
package buildinfo

var (
	// Version is the product version from version.txt.
	Version = "0.0.0-dev"
	// BuildID identifies one build. The UI and core must have the same one.
	BuildID = "dev"
)
