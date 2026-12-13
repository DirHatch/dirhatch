// SPDX-License-Identifier: MPL-2.0

package terminal

import (
	"crypto/sha256"
	"embed"
	"encoding/hex"
	"fmt"
	"io/fs"
	"os"
	"path/filepath"
	"runtime"
	"strings"
)

// The scripts tell the terminal the current folder and mark the prompt, so
// the file panel can follow the shell. See shellintegration/.
//
//go:embed all:shellintegration
var scripts embed.FS

// manualScriptName is a script for zsh or bash that the user can load in a
// shell DirHatch did not start (for example after sudo -s).
const manualScriptName = "dirhatch-integration.sh"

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
	shell := strings.TrimSuffix(filepath.Base(program), ".exe")
	if shell != "zsh" && shell != "bash" {
		return integration{}, false
	}
	dir, err := installScripts()
	if err != nil {
		return integration{}, false
	}
	result := integration{manualScript: filepath.Join(dir, manualScriptName)}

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

// installScripts writes the scripts to a folder named after their content,
// so different DirHatch versions never mix, and returns the folder.
func installScripts() (string, error) {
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
		return nil
	})
	if err != nil {
		return "", err
	}

	base, err := os.UserCacheDir()
	if err != nil {
		base = os.TempDir()
	}
	dir := filepath.Join(base, "DirHatch", "shell-integration", hex.EncodeToString(hash.Sum(nil))[:16])
	if _, err := os.Stat(filepath.Join(dir, manualScriptName)); err == nil {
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
	err = fs.WalkDir(scripts, "shellintegration", func(name string, d fs.DirEntry, err error) error {
		if err != nil {
			return err
		}
		target := filepath.Join(tmp, filepath.FromSlash(strings.TrimPrefix(name, "shellintegration")))
		if d.IsDir() {
			return os.MkdirAll(target, 0o755)
		}
		data, err := scripts.ReadFile(name)
		if err != nil {
			return err
		}
		return os.WriteFile(target, data, 0o644)
	})
	if err != nil {
		return "", err
	}
	if err := os.WriteFile(filepath.Join(tmp, manualScriptName), []byte(manualScript(dir)), 0o644); err != nil {
		return "", err
	}
	if err := os.Rename(tmp, dir); err != nil {
		// Another DirHatch process may have installed the same scripts.
		if _, statErr := os.Stat(filepath.Join(dir, manualScriptName)); statErr == nil {
			return dir, nil
		}
		return "", err
	}
	return dir, nil
}

func manualScript(dir string) string {
	quote := func(p string) string { return "'" + strings.ReplaceAll(p, "'", `'\''`) + "'" }
	return fmt.Sprintf(`# DirHatch shell integration for a shell started inside the terminal, for
# example with sudo -s. Load it with:  . %s
if [ -n "$ZSH_VERSION" ]; then
  . %s
elif [ -n "$BASH_VERSION" ]; then
  . %s
fi
`, quote(filepath.Join(dir, manualScriptName)),
		quote(filepath.Join(dir, "dirhatch.zsh")), quote(filepath.Join(dir, "dirhatch.bash")))
}
