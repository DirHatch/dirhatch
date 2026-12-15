# SPDX-License-Identifier: MPL-2.0
#
# DirHatch shell integration: lends root rights to the file panels. A root
# shell that DirHatch switched to (sudo -s, su; see switch.sh) runs it once,
# at its first prompt:
#
#   sh lend.sh SHELL_PID BASE_UID [CORE]
#
# It starts an SFTP server as root on two named pipes that only the base
# user (the user of the shell DirHatch started) can open, and tells DirHatch
# where they are with OSC 6973;lend;<folder>;<token>. DirHatch checks the
# owners and opens the pipes. A supervisor stops the server when the root
# shell exits, or after 10 seconds if DirHatch never opened the pipes.

shell_pid=$1 base_uid=$2 core=$3
case $shell_pid$base_uid in '' | *[!0-9]*) exit 0 ;; esac
[ "$(id -u)" = 0 ] && [ "$base_uid" != 0 ] || exit 0

failed() {
  printf '\033]6973;lend-failed;%s\007' "$1"
  exit 0
}

# trusted: root owns $1 and every folder above it, and nobody else can write
# them. Links are not trusted (ls shows their own rwxrwxrwx). (sh has no
# local variables: this one has its own name.)
trusted() {
  trusted_path=$1
  while :; do
    set -- $(LC_ALL=C ls -ldn -- "$trusted_path" 2>/dev/null)
    [ "$3" = 0 ] || return 1
    case $1 in ?????w* | ????????w*) return 1 ;; esac
    [ "$trusted_path" != / ] || return 0
    trusted_path=$(dirname -- "$trusted_path")
  done
}

server= arg=
for p in /usr/libexec/sftp-server /usr/lib/openssh/sftp-server \
  /usr/libexec/openssh/sftp-server /usr/lib/ssh/sftp-server \
  /usr/libexec/ssh/sftp-server /usr/lib/sftp-server; do
  if [ -f "$p" ] && [ -x "$p" ] && trusted "$p"; then
    server=$p
    break
  fi
done
# The DirHatch core can serve SFTP too, but only if a package installed it
# where only root can change it.
if [ -z "$server" ] && [ -n "$core" ] && [ -f "$core" ] && trusted "$core"; then
  server=$core arg=sftp-server
fi
[ -n "$server" ] || failed no-sftp-server

umask 077
dir=$(mktemp -d /tmp/dirhatch-lend.XXXXXXXX) || failed mktemp
# The folder stays root's, so nobody else can replace the pipes; the base
# user can open them by name, and nobody else can open them at all.
if ! chmod 711 "$dir" || ! mkfifo -m 600 "$dir/in" "$dir/out" ||
  ! chown "$base_uid" "$dir/in" "$dir/out"; then
  rm -rf "$dir"
  failed pipes
fi
token=$(od -An -N16 -tx1 /dev/urandom 2>/dev/null | tr -d ' \n')
if [ -z "$token" ]; then
  rm -rf "$dir"
  failed token
fi

(
  trap '' HUP INT QUIT TSTP
  # The server waits until DirHatch opens both pipes, removes their folder,
  # and checks the token in the first line before it speaks SFTP.
  DIRHATCH_TOKEN=$token sh -c '
    exec <"$1/in" >"$1/out" 2>/dev/null
    rm -rf "$1"
    IFS= read -r t || exit 1
    [ "$t" = "$DIRHATCH_TOKEN" ] || exit 1
    unset DIRHATCH_TOKEN
    shift
    exec "$@"' dirhatch-lend "$dir" "$server" $arg &
  server_pid=$!
  waited=0
  while kill -0 "$shell_pid" 2>/dev/null && kill -0 "$server_pid" 2>/dev/null; do
    # Never opened: stop the waiting server before removing the pipes.
    if [ "$waited" -ge 10 ] && [ -d "$dir" ]; then
      break
    fi
    sleep 1
    waited=$((waited + 1))
  done
  kill "$server_pid" 2>/dev/null
  wait "$server_pid" 2>/dev/null
  rm -rf "$dir"
) </dev/null >/dev/null 2>&1 &

printf '\033]6973;lend;%s;%s\007' "$dir" "$token"
