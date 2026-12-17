// SPDX-License-Identifier: MPL-2.0

package terminal

import (
	"crypto/sha256"
	"embed"
	"encoding/hex"
	"fmt"
	"io/fs"
	"os"
	"path"
	"path/filepath"
	"runtime"
	"strings"
)

// The scripts tell the terminal the current folder and mark the prompt, so
// the file panel can follow the shell. See shellintegration/.
//
//go:embed all:shellintegration
var scripts embed.FS

// ManualScriptName is a script for zsh or bash that the user can load in a
// shell DirHatch did not start (for example after sudo -s).
const ManualScriptName = "dirhatch-integration.sh"

// integration describes how to start a shell with the DirHatch hooks.
type integration struct {
	args []string
	env  []string
	// manualScript is the path of manualScriptName.
	manualScript string
}

// shellIntegration returns the arguments and environment that add the hooks
// to program, or ok=false if the shell is not supported.
func shellIntegration(program string, args []string) (integration, bool) {
	if runtime.GOOS == "windows" {
		return integration{}, false
	}
	if !SupportsIntegration(program) {
		return integration{}, false
	}
	shell := strings.TrimSuffix(filepath.Base(program), ".exe")
	dir, err := installScripts()
	if err != nil {
		return integration{}, false
	}
	result := integration{manualScript: filepath.Join(dir, ManualScriptName)}

	switch shell {
	case "zsh":
		result.args = args
		result.env = []string{"ZDOTDIR=" + filepath.Join(dir, "zsh")}
		if user, ok := os.LookupEnv("ZDOTDIR"); ok {
			result.env = append(result.env, "DIRHATCH_USER_ZDOTDIR="+user, "DIRHATCH_ZDOTDIR_WAS_SET=1")
		}
	case "bash":
		// bash ignores --init-file in a login shell, so bash-init.sh loads
		// the login files itself.
		login := false
		for _, a := range args {
			if a == "-l" || a == "--login" {
				login = true
				continue
			}
			result.args = append(result.args, a)
		}
		result.args = append([]string{"--init-file", filepath.Join(dir, "bash-init.sh")}, result.args...)
		if login {
			result.env = []string{"DIRHATCH_LOGIN=1"}
		}
	}
	return result, true
}

// IntegrationFiles returns the hook scripts (paths relative to the scripts
// folder, with "/") and a short hash of their content.
func IntegrationFiles() (map[string][]byte, string, error) {
	files := map[string][]byte{}
	hash := sha256.New()
	err := fs.WalkDir(scripts, "shellintegration", func(name string, d fs.DirEntry, err error) error {
		if err != nil || d.IsDir() {
			return err
		}
		data, err := scripts.ReadFile(name)
		if err != nil {
			return err
		}
		fmt.Fprintf(hash, "%s\x00%d\x00", name, len(data))
		hash.Write(data)
		files[strings.TrimPrefix(name, "shellintegration/")] = data
		return nil
	})
	if err != nil {
		return nil, "", err
	}
	return files, hex.EncodeToString(hash.Sum(nil))[:16], nil
}

// installScripts writes the scripts to a folder named after their content,
// so different DirHatch versions never mix, and returns the folder.
func installScripts() (string, error) {
	files, hash, err := IntegrationFiles()
	if err != nil {
		return "", err
	}

	// The cache folder is the user's own. A shared folder like /tmp is not:
	// another user could put hooks there first.
	base, err := os.UserCacheDir()
	if err != nil {
		return "", err
	}
	dir := filepath.Join(base, "DirHatch", "shell-integration", hash)
	if _, err := os.Stat(filepath.Join(dir, ManualScriptName)); err == nil {
		return dir, nil
	}

	// Write to a temporary folder first, then rename, so a half-written
	// folder is never used.
	if err := os.MkdirAll(filepath.Dir(dir), 0o755); err != nil {
		return "", err
	}
	tmp, err := os.MkdirTemp(filepath.Dir(dir), "tmp-")
	if err != nil {
		return "", err
	}
	defer os.RemoveAll(tmp)
	if err := os.Chmod(tmp, 0o755); err != nil {
		return "", err
	}
	for name, data := range files {
		target := filepath.Join(tmp, filepath.FromSlash(name))
		if err := os.MkdirAll(filepath.Dir(target), 0o755); err != nil {
			return "", err
		}
		if err := os.WriteFile(target, data, ScriptMode(name)); err != nil {
			return "", err
		}
	}
	if err := os.WriteFile(filepath.Join(tmp, ManualScriptName), []byte(ManualScript(dir, filepath.Join)), 0o644); err != nil {
		return "", err
	}
	if err := os.Rename(tmp, dir); err != nil {
		// Another DirHatch process may have installed the same scripts.
		if _, statErr := os.Stat(filepath.Join(dir, ManualScriptName)); statErr == nil {
			return dir, nil
		}
		return "", err
	}
	return dir, nil
}

// ScriptMode returns the permissions of a hook file: bin/sudo and bin/su
// are programs that the hooks put first in PATH.
func ScriptMode(name string) os.FileMode {
	if strings.HasPrefix(name, "bin/") {
		return 0o755
	}
	return 0o644
}

// ManualScript returns the script that loads the hooks into a zsh or bash
// started inside the terminal, for scripts installed in dir. join builds
// paths (filepath.Join locally, path.Join on a server).
func ManualScript(dir string, join func(...string) string) string {
	return fmt.Sprintf(`# DirHatch shell integration for a shell started inside the terminal, for
# example with sudo -s. Load it with:  . %s
if [ -n "$ZSH_VERSION" ]; then
  . %s
elif [ -n "$BASH_VERSION" ]; then
  . %s
fi
`, ShellQuote(join(dir, ManualScriptName)), ShellQuote(join(dir, "dirhatch.zsh")),
		ShellQuote(join(dir, "dirhatch.bash")))
}

// ShellQuote quotes s as one word for a POSIX shell or fish. Backslashes go
// outside the quotes, because fish also reads \\ and \' inside them.
func ShellQuote(s string) string {
	return "'" + shellQuoter.Replace(s) + "'"
}

var shellQuoter = strings.NewReplacer(`'`, `'\''`, `\`, `'\\'`)

// QuotesKnown reports whether shell (a path such as a server's $SHELL) reads
// each ShellQuote word as one word: a POSIX shell or fish. In another shell
// such a word could run a command.
func QuotesKnown(shell string) bool {
	switch path.Base(shell) {
	case "sh", "bash", "zsh", "dash", "ash", "ksh", "ksh93", "mksh", "lksh", "oksh", "pdksh", "yash", "posh",
		"fish":
		return true
	}
	return false
}

// RemoteCommand returns the command line that starts shell (the user's
// login shell on a server) in dir, with the hooks from scriptsDir and their
// token (see Environment) if it is zsh or bash and scriptsDir is set. It is
// run by the server with "$SHELL -c". It returns "" for shells whose quotes
// DirHatch does not know (see QuotesKnown): start those as a plain login
// shell instead.
func RemoteCommand(shell, dir, scriptsDir, version, token string) string {
	if !QuotesKnown(shell) {
		return ""
	}
	name := path.Base(shell)
	var b strings.Builder
	if dir != "" {
		fmt.Fprintf(&b, "cd -- %s 2>/dev/null; ", ShellQuote(dir))
	}
	if name == "fish" {
		fmt.Fprintf(&b, "set -gx TERM_PROGRAM DirHatch; set -gx TERM_PROGRAM_VERSION %s; "+
			"set -gx COLORTERM truecolor; exec %s -l", ShellQuote(version), ShellQuote(shell))
		return b.String()
	}
	env := fmt.Sprintf("TERM_PROGRAM=DirHatch TERM_PROGRAM_VERSION=%s COLORTERM=truecolor ", ShellQuote(version))
	if scriptsDir != "" && token != "" {
		// Visible to other users in `ps` only until the shell starts.
		env += "DIRHATCH_TOKEN=" + ShellQuote(token) + " "
	}
	switch {
	case scriptsDir != "" && name == "zsh":
		b.WriteString(`if [ -n "${ZDOTDIR+x}" ]; then DIRHATCH_USER_ZDOTDIR=$ZDOTDIR; ` +
			`DIRHATCH_ZDOTDIR_WAS_SET=1; export DIRHATCH_USER_ZDOTDIR DIRHATCH_ZDOTDIR_WAS_SET; fi; `)
		fmt.Fprintf(&b, "%sZDOTDIR=%s exec %s -l", env, ShellQuote(path.Join(scriptsDir, "zsh")), ShellQuote(shell))
	case scriptsDir != "" && name == "bash":
		fmt.Fprintf(&b, "%sDIRHATCH_LOGIN=1 exec %s --init-file %s", env, ShellQuote(shell),
			ShellQuote(path.Join(scriptsDir, "bash-init.sh")))
	default:
		fmt.Fprintf(&b, "%sexec %s -l", env, ShellQuote(shell))
	}
	return b.String()
}

// SupportsIntegration reports whether the hooks work in shell.
func SupportsIntegration(shell string) bool {
	name := strings.TrimSuffix(path.Base(strings.ReplaceAll(shell, `\`, "/")), ".exe")
	return name == "zsh" || name == "bash"
}
