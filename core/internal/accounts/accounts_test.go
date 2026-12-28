// SPDX-License-Identifier: MPL-2.0

package accounts

import (
	"os"
	"runtime"
	"testing"
)

func TestFiles(t *testing.T) {
	a := Parse("# comment\nroot:x:0:0:root:/root:/bin/sh\ntoor:x:0:0::/:/bin/sh\r\nweb:x:33:33::/:\n"+
		"+nis::1:1\nbroken\nbad:x:-1:0\nkeep:x:4294967295:0\n1000:x:7:7::/:\n", "wheel:x:0:\nwww:x:33:web\n")
	if a.User(0) != "root" || a.User(33) != "web" || a.User(1) != "" || a.Group(33) != "www" || a.Group(5) != "" {
		t.Fatalf("names: %q %q %q %q", a.User(0), a.User(33), a.User(1), a.Group(33))
	}
	for _, tc := range []struct {
		text string
		id   uint32
		ok   bool
	}{{"web", 33, true}, {"toor", 0, true}, {"1000", 7, true}, {"1001", 1001, true}, {"nobody", 0, false},
		{"4294967295", 0, false}, {"-1", 0, false}, {"", 0, false}, {"keep", 0, false}} {
		if id, ok := Resolve(tc.text, a.UserID); ok != tc.ok || ok && id != tc.id {
			t.Errorf("%q: %d, %v", tc.text, id, ok)
		}
	}
	if id, ok := Resolve("www", a.GroupID); !ok || id != 33 {
		t.Errorf("group: %d, %v", id, ok)
	}
}

func TestLocal(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("no numbers for users")
	}
	var a Local
	if a.User(0) != "root" {
		t.Fatalf("user 0: %q", a.User(0))
	}
	if id, ok := a.UserID("root"); !ok || id != 0 {
		t.Fatalf("root: %d, %v", id, ok)
	}
	me := uint32(os.Getuid())
	if name := a.User(me); name != "" {
		if id, ok := a.UserID(name); !ok || id != me {
			t.Fatalf("%s: %d, %v", name, id, ok)
		}
	}
	if name := a.Group(0); name == "" {
		t.Fatal("group 0 has no name")
	}
}
