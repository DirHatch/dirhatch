// SPDX-License-Identifier: MPL-2.0

// Package accounts finds the names of users and groups, on this computer or
// from a server's account files.
package accounts

import (
	"math"
	"os/user"
	"strconv"
	"strings"
)

// Accounts translates between names and IDs.
type Accounts interface {
	// User and Group return the name of an ID, or "" if it is not known.
	User(uid uint32) string
	Group(gid uint32) string
	UserID(name string) (uint32, bool)
	GroupID(name string) (uint32, bool)
}

// Local is this computer's accounts (not on Windows, which has no numbers
// for them).
type Local struct{}

// User implements Accounts.
func (Local) User(uid uint32) string {
	u, err := user.LookupId(strconv.FormatUint(uint64(uid), 10))
	if err != nil {
		return ""
	}
	return u.Username
}

// Group implements Accounts.
func (Local) Group(gid uint32) string {
	g, err := user.LookupGroupId(strconv.FormatUint(uint64(gid), 10))
	if err != nil {
		return ""
	}
	return g.Name
}

// UserID implements Accounts.
func (Local) UserID(name string) (uint32, bool) {
	u, err := user.Lookup(name)
	if err != nil {
		return 0, false
	}
	return parseID(u.Uid)
}

// GroupID implements Accounts.
func (Local) GroupID(name string) (uint32, bool) {
	g, err := user.LookupGroup(name)
	if err != nil {
		return 0, false
	}
	return parseID(g.Gid)
}

// Files is the accounts in the contents of /etc/passwd and /etc/group.
// Accounts from other sources (LDAP, NIS, macOS) are not known.
type Files struct{ users, groups table }

type table struct {
	names map[uint32]string
	ids   map[string]uint32
}

// Parse reads the contents of /etc/passwd and /etc/group.
func Parse(passwd, group string) *Files {
	return &Files{users: parse(passwd), groups: parse(group)}
}

// parse reads the name (first field) and ID (third field) of each line. The
// first line for a name or an ID counts, as in the C library.
func parse(text string) table {
	t := table{names: map[uint32]string{}, ids: map[string]uint32{}}
	for line := range strings.Lines(text) {
		f := strings.Split(strings.TrimRight(line, "\r\n"), ":")
		if len(f) < 3 || f[0] == "" || strings.ContainsRune("#+-", rune(f[0][0])) {
			continue
		}
		id, ok := parseID(f[2])
		if !ok {
			continue
		}
		if _, seen := t.names[id]; !seen {
			t.names[id] = f[0]
		}
		if _, seen := t.ids[f[0]]; !seen {
			t.ids[f[0]] = id
		}
	}
	return t
}

// User implements Accounts.
func (f *Files) User(uid uint32) string { return f.users.names[uid] }

// Group implements Accounts.
func (f *Files) Group(gid uint32) string { return f.groups.names[gid] }

// UserID implements Accounts.
func (f *Files) UserID(name string) (uint32, bool) {
	id, ok := f.users.ids[name]
	return id, ok
}

// GroupID implements Accounts.
func (f *Files) GroupID(name string) (uint32, bool) {
	id, ok := f.groups.ids[name]
	return id, ok
}

// Resolve returns the ID for text, a name or a number, as chown reads it: a
// name first. lookup is UserID or GroupID.
func Resolve(text string, lookup func(string) (uint32, bool)) (uint32, bool) {
	if id, ok := lookup(text); ok {
		return id, true
	}
	return parseID(text)
}

// parseID refuses the highest number: it means "keep it" in chown.
func parseID(text string) (uint32, bool) {
	id, err := strconv.ParseUint(text, 10, 32)
	return uint32(id), err == nil && id != math.MaxUint32
}
