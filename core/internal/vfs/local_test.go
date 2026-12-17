// SPDX-License-Identifier: MPL-2.0

package vfs

import (
	"path/filepath"
	"runtime"
	"testing"
)

func TestLocalCheckName(t *testing.T) {
	for _, name := range []string{"a", "a.txt", ".hidden", "..a", "a..b", "...a", "two words", "caf\u00e9", "-rf",
		"notes.txt~", "file.~1~", "Document~1.doc", "a~b", "~1"} {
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
	for _, name := range []string{`..\a`, `a\b`, `\a`, `C:a`, `C:\a`, "file:stream", "NUL", "COM1", "a.", "a ", "...", ".. ",
		"GIT~1", "git~1", "SSH~1", "PROGRA~1", "DOCUME~1.TXT", "AB12C~12"} {
		if refused := (Local{}).CheckName(name) != nil; refused != (runtime.GOOS == "windows") {
			t.Errorf("%q: refused %v", name, refused)
		}
	}
}

// Windows 11 and Server 2025 no longer read "nul.txt" as the device NUL;
// older versions do. CheckName follows what this Windows does.
func TestLocalCheckNameDeviceWithExtension(t *testing.T) {
	if runtime.GOOS != "windows" {
		if err := (Local{}).CheckName("nul.txt"); err != nil {
			t.Fatalf("refused: %v", err)
		}
		return
	}
	if (Local{}).CheckName("nul.txt") == nil && !filepath.IsLocal("nul.txt") {
		t.Fatal("accepted a name this Windows reads as a device")
	}
}

func TestShortName(t *testing.T) {
	for name, want := range map[string]bool{
		"GIT~1": true, "git~1": true, "PROGRA~1": true, "DOCUME~1.TXT": true, "AB12C~12": true, "A~1.B": true,
		"Document~1.doc": false, "notes.txt~": false, "file.~1~": false, "GIT~1.html": false, "~1": false,
		"a~b": false, "GIT~": false, "git": false, ".git": false,
	} {
		if got := shortName(name); got != want {
			t.Errorf("shortName(%q) = %v, want %v", name, got, want)
		}
	}
}
