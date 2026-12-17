# SPDX-License-Identifier: MPL-2.0
#
# DirHatch shell integration: the boot script. It runs as the new user after
# sudo or su (see switch.sh), in the folder sudo or su started in. switch.sh
# puts DH_KIND, DH_SHELL, DH_BASE_UID, DH_CORE, and DH_TOKEN_FILE before this
# text, and the hook files (__dh_put) and __dh_start after it.
#
# It writes the hook files to a new private folder and starts the shell with
# them. The shell is never a login shell: after sudo -i or su - the shell
# that ran this script already read the profile files.

umask 077
__dh_dir=$(mktemp -d "${TMPDIR:-/tmp}/dirhatch.XXXXXXXX" 2>/dev/null) || __dh_dir=

__dh_put() {
  if [ -z "$__dh_dir" ]; then
    cat >/dev/null
    return
  fi
  case $1 in */*) mkdir -p "$__dh_dir/${1%/*}" ;; esac
  cat >"$__dh_dir/$1" || {
    rm -rf "$__dh_dir"
    __dh_dir=
    return
  }
  case $1 in bin/*) chmod 700 "$__dh_dir/$1" ;; esac
}

__dh_start() {
  if [ "$DH_KIND" = s ]; then
    __dh_shell=$DH_SHELL
  else
    __dh_shell=${SHELL:-/bin/sh}
  fi
  [ -x "$__dh_shell" ] || __dh_shell=/bin/sh
  unset DIRHATCH_LOGIN
  # The terminal's token for the hooks' prompt marks; sudo does not pass it
  # on. Without it, DirHatch does not type into this shell.
  if [ -n "${DH_TOKEN_FILE-}" ]; then
    DIRHATCH_TOKEN=$(cat "$DH_TOKEN_FILE" 2>/dev/null)
    rm -f "$DH_TOKEN_FILE"
    export DIRHATCH_TOKEN
  fi

  case $__dh_shell in
    */bash | bash | */zsh | zsh) ;;
    *)
      [ -z "$__dh_dir" ] || rm -rf "$__dh_dir"
      __dh_dir=
      ;;
  esac
  [ -n "$__dh_dir" ] || exec "$__dh_shell"

  DIRHATCH_SWITCH_DIR=$__dh_dir
  DIRHATCH_BASE_UID=$DH_BASE_UID
  export DIRHATCH_SWITCH_DIR DIRHATCH_BASE_UID
  if [ -n "$DH_CORE" ]; then
    DIRHATCH_CORE=$DH_CORE
    export DIRHATCH_CORE
  fi
  case $__dh_shell in
    *bash) exec "$__dh_shell" --init-file "$__dh_dir/bash-init.sh" ;;
  esac
  if [ -n "${ZDOTDIR+x}" ]; then
    DIRHATCH_USER_ZDOTDIR=$ZDOTDIR
    DIRHATCH_ZDOTDIR_WAS_SET=1
    export DIRHATCH_USER_ZDOTDIR DIRHATCH_ZDOTDIR_WAS_SET
  fi
  ZDOTDIR=$__dh_dir/zsh
  export ZDOTDIR
  exec "$__dh_shell"
}
