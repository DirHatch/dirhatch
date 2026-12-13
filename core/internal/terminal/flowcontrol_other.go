// SPDX-License-Identifier: MPL-2.0

//go:build !(darwin || linux || freebsd || netbsd || openbsd || dragonfly)

package terminal

import "os"

// DisableFlowControl does nothing: ConPTY on Windows has no XON/XOFF.
func DisableFlowControl(*os.File) error { return nil }
