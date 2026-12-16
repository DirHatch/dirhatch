# SPDX-License-Identifier: MPL-2.0
#
# DirHatch shell integration: bin/sudo and bin/su load this. The hooks put
# bin/ first in PATH, so `sudo -s` reaches it also through the user's own
# sudo function or alias, which usually run `command sudo`. It asks
# switch.sh what to run (sudo -s, sudo -i, sudo su, su: the new shell gets
# the hooks), and otherwise runs the real program unchanged.
#
# DIRHATCH_SUDO_HOOKS=0 turns it off; /usr/bin/sudo always runs the real one.

__dh_name=${0##*/}
__dh_bin=${0%/*}
__dh_hooks=${__dh_bin%/*}

# The real program, and everything it starts (the root shell too), must not
# find this folder again.
set -f
__dh_ifs=$IFS
IFS=:
__dh_path=
for __dh_p in $PATH; do
  [ "$__dh_p" = "$__dh_bin" ] || __dh_path=${__dh_path:+$__dh_path:}$__dh_p
done
IFS=$__dh_ifs
set +f
PATH=$__dh_path
export PATH

if [ -t 0 ] && [ -t 1 ] && [ "${DIRHATCH_SUDO_HOOKS-}" != 0 ]; then
  __dh_cmd=$(sh "$__dh_hooks/switch.sh" "$__dh_hooks" "${DIRHATCH_BASE_UID:-$(id -u)}" \
    "${DIRHATCH_CORE-}" "$__dh_name" "$@" 2>/dev/null)
  if [ -n "$__dh_cmd" ]; then
    eval "exec $__dh_cmd"
  fi
fi
exec "$__dh_name" "$@"
