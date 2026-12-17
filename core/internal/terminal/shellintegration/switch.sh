# SPDX-License-Identifier: MPL-2.0
#
# DirHatch shell integration: turns `sudo -s`, `sudo -i`, `sudo su [-]`, and
# `su [-] [user]` into a command that starts the new user's shell with the
# DirHatch hooks. bin/sudo and bin/su run it (see wrap.sh):
#
#   sh switch.sh DIR BASE_UID CORE sudo|su ARGS...
#
# DIR has the hook files. BASE_UID is the uid of the shell DirHatch started.
# CORE is the DirHatch core on this computer, or empty on a server. It prints
# the command to run (words quoted for eval), or nothing if ARGS are not one
# of the forms above: then the real program runs unchanged.
#
# With -s and -i, sudo joins the command into one string for the shell's -c
# and puts a backslash before every character except letters, digits, _, -,
# and $. So the command must be one line without $. It is
#
#   exec /bin/sh -c "`printf '<script, encoded>'`" dirhatch
#
# sudo keeps this command line while the new shell runs, so `ps` shows it to
# every user. When the target is root and DIR is on a local disk, the script
# is short: it reads the boot script (boot.sh with the hook files after it)
# from DIR/bundle.sh, checks its SHA-256, and runs it. Otherwise, for
# example for another user who cannot read DIR or a home folder on NFS
# (where root may not read it), the script is the whole boot script.

dir=$1 base_uid=$2 core=$3 program=$4
[ $# -ge 4 ] || exit 0
shift 4

files='dirhatch.bash dirhatch.zsh bash-init.sh switch.sh boot.sh lend.sh wrap.sh
bin/sudo bin/su zsh/.zshenv zsh/.zprofile zsh/.zshrc'
for f in $files; do
  [ -r "$dir/$f" ] || exit 0
done
case $base_uid in '' | *[!0-9]*) exit 0 ;; esac

# q quotes $1 for a shell.
q() {
  printf "'%s'" "$(printf '%s' "$1" | sed "s/'/'\\\\''/g")"
}

# escape puts a backslash before every character that is not a letter or a
# digit, like sudo does with `sudo -s COMMAND`.
escape() {
  printf '%s' "$1" | LC_ALL=C sed 's/[^A-Za-z0-9]/\\&/g'
}

# encode turns its input into a printf format on one line with no $, no
# quotes or backquotes, and no backslash except before a digit or n.
encode() {
  LC_ALL=C sed -e 's/\\/\\134/g' -e 's/%/%%/g' -e "s/'/\\\\047/g" \
    -e 's/\$/\\044/g' -e 's/"/\\042/g' -e 's/`/\\140/g' |
    LC_ALL=C awk '{ printf "%s\\n", $0 }'
}

# vars prints the boot script's settings. $1: s (start the shell $2) or t
# (start the target user's $SHELL).
vars() {
  printf 'DH_KIND=%s DH_SHELL=%s DH_BASE_UID=%s DH_CORE=%s DH_TOKEN_FILE=%s\n' \
    "$(q "$1")" "$(q "$2")" "$(q "$base_uid")" "$(q "$core")" "$(q "${token_file-}")"
}

# write_token writes the terminal's token (for the prompt marks, see
# dirhatch.bash) to a file in DIR that only this user and root can read, and
# sets token_file. Not on the command line: `ps` shows that to every user.
write_token() {
  token_file=
  [ -n "${DIRHATCH_TOKEN-}" ] || return 0
  # One file for each terminal; the boot script removes it.
  f=$dir/.token-$(printf '%s' "$DIRHATCH_TOKEN" | cksum | cut -d' ' -f1)
  (umask 077 && printf '%s\n' "$DIRHATCH_TOKEN" >"$f") 2>/dev/null && token_file=$f
}

# body prints the boot script without its settings.
body() {
  cat "$dir/boot.sh"
  for f in $files; do
    printf "__dh_put %s <<'__DIRHATCH_EOF__'\n" "$f"
    cat "$dir/$f"
    printf '__DIRHATCH_EOF__\n'
  done
  printf '__dh_start\n'
}

# sha prints the SHA-256 of its input in hex (Linux, BusyBox, macOS), or
# nothing.
sha() {
  { sha256sum || shasum -a 256; } 2>/dev/null | cut -c1-64
}

# local_disk: root can read DIR. Network file systems may map root to
# nobody (NFS root_squash).
local_disk() {
  case $(uname -s 2>/dev/null) in Linux) ;; *) return 0 ;; esac
  fs=$(stat -f -c %T "$dir" 2>/dev/null) || return 1
  case $fs in
    nfs* | cifs | smb* | fuse* | 9p | afs | ceph | gluster* | lustre | gpfs | UNKNOWN* | '') return 1 ;;
  esac
}

# short prints the short script, or fails.
short() {
  [ -n "$to_root" ] && local_disk || return 1
  bundle=$dir/bundle.sh
  if [ ! -f "$bundle" ]; then
    tmp=$dir/.bundle.$$
    if ! body >"$tmp" 2>/dev/null || ! mv -f "$tmp" "$bundle" 2>/dev/null; then
      rm -f "$tmp"
      return 1
    fi
  fi
  sum=$(printf '%s\n' "$(cat "$bundle")" | sha)
  [ ${#sum} -eq 64 ] || return 1
  write_token
  vars "$1" "$2"
  # The hash is checked on the very text that runs, read once.
  printf 's=`cat %s 2>/dev/null` && [ "`printf %s "$s" | { sha256sum || shasum -a 256; } 2>/dev/null | cut -c1-64`" = %s ] && eval "$s"\n' \
    "$(q "$bundle")" "'%s\n'" "$sum"
  printf "echo 'DirHatch: no panel sync in this shell: its user cannot read the hooks.' >&2\n"
  printf '[ "$DH_KIND" = s ] && [ -x "$DH_SHELL" ] && exec "$DH_SHELL"\nexec "${SHELL:-/bin/sh}"\n'
}

# code sets c to the command that runs the boot script.
code() {
  data=$(short "$1" "$2" | encode)
  if [ -z "$data" ]; then
    data=$({
      vars "$1" "$2"
      body
    } | encode)
  fi
  [ -n "$data" ] || exit 0
  c=$(printf 'exec /bin/sh -c "`printf %s`" dirhatch' "'$data'")
  # One argument may not be longer than 128 KiB on Linux.
  [ ${#c} -le 60000 ] || exit 0
}

# root: $1 names root (sudo -u, su USER).
root() {
  case $1 in '' | root | '#0') return 0 ;; esac
  return 1
}

# su_words sets words to the su arguments that start the boot script, from
# the arguments typed after su: [-|-l|--login] [user].
su_words() {
  login= user=
  while [ $# -gt 0 ]; do
    case $1 in
      - | -l | --login) login=1 ;;
      -*) exit 0 ;;
      *)
        [ -z "$user" ] || exit 0
        user=$1
        ;;
    esac
    shift
  done

  case $(uname -s 2>/dev/null) in
    Darwin | *BSD | DragonFly) flavor=bsd ;;
    *)
      case $(su --help 2>&1 </dev/null) in
        # util-linux: plain -c starts a new session without a terminal.
        *--session-command*) flavor=util-linux ;;
        *BusyBox*) flavor=busybox ;;
        *) exit 0 ;;
      esac
      ;;
  esac

  to_root=
  root "$user" && to_root=1
  code t ''
  command="$(escape /bin/sh) $(escape -c) $(escape "$c")"
  case $flavor in
    util-linux)
      words="--session-command $(q "$command")"
      [ -z "$login" ] || words="$words -"
      [ -z "$user" ] || words="$words $(q "$user")"
      ;;
    busybox)
      words=
      [ -z "$login" ] || words="-l "
      words="$words-c $(q "$command")"
      [ -z "$user" ] || words="$words $(q "$user")"
      ;;
    bsd)
      words=
      [ -z "$login" ] || words="-l "
      # The arguments after the user name go to the target's shell.
      words="$words$(q "${user:-root}") -c $(q "$command")"
      ;;
  esac
}

case $program in
  su)
    su_words "$@"
    printf 'su %s\n' "$words"
    ;;
  sudo)
    kept= mode= target=
    while [ $# -gt 0 ]; do
      case $1 in
        --)
          shift
          break
          ;;
        --*) exit 0 ;;
        -?*)
          kept="$kept $(q "$1")"
          opt=${1#-}
          while [ -n "$opt" ]; do
            o=${opt%"${opt#?}"}
            opt=${opt#?}
            case $o in
              s | i)
                [ -z "$mode" ] || exit 0
                mode=$o
                ;;
              H | E | k | n) ;;
              u | g)
                # The value is the rest of this word, or the next word.
                value=$opt
                if [ -z "$opt" ]; then
                  [ $# -ge 2 ] || exit 0
                  shift
                  kept="$kept $(q "$1")"
                  value=$1
                fi
                [ "$o" = g ] || target=$value
                opt=
                ;;
              *) exit 0 ;;
            esac
          done
          ;;
        *) break ;;
      esac
      shift
    done

    if [ $# -eq 0 ]; then
      to_root=
      root "$target" && to_root=1
      case $mode in
        s) code s "${SHELL:-/bin/sh}" ;;
        i) code t '' ;;
        *) exit 0 ;;
      esac
      printf 'sudo%s -- /bin/sh -c %s\n' "$kept" "$(q "$c")"
    elif [ "$1" = su ] && [ -z "$mode" ]; then
      shift
      su_words "$@"
      printf 'sudo%s su %s\n' "$kept" "$words"
    fi
    ;;
esac
