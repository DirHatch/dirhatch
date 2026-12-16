// SPDX-License-Identifier: MPL-2.0

package vfs

import (
	"runtime"
	"testing"
)

func TestLocalCheckName(t *testing.T) {
	for _, name := range []string{"a", "a.txt", ".hidden", "..a", "a..b", "...a", "two words", "caf\u00e9", "-rf"} {
		if err := (Local{}).CheckName(name); err != nil {
			t.Errorf("%q refused: %v", name, err)
		}
	}
	for _, name := range []string{"", ".", "..", "/", "a/b", "../a", "/etc", "a\x00b"} {
		if (Local{}).CheckName(name) == nil {
			t.Errorf("%q accepted", name)
		}
	}
	// Plain names on macOS and Linux, something else on Windows.
	for _, name := range []string{`..\a`, `a\b`, `\a`, `C:a`, `C:\a`, "file:stream", "NUL", "nul.txt", "COM1", "a.", "a ", "...", ".. "} {
		if refused := (Local{}).CheckName(name) != nil; refused != (runtime.GOOS == "windows") {
			t.Errorf("%q: refused %v", name, refused)
		}
	}
}
