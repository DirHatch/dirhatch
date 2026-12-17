# SPDX-License-Identifier: MPL-2.0
#
# DirHatch shell integration for bash (3.2 and newer). It tells the terminal
# the current folder (OSC 7) and where the prompt starts and ends (OSC 133 A
# and B), so the file panel can follow the shell. It does not change the
# user's startup files.

[[ -n $__dirhatch_hooked ]] && return
__dirhatch_hooked=1

# The folder with the hook files, and who started this shell: DirHatch
# itself, or the boot script after sudo or su (see switch.sh).
__dirhatch_dir=${BASH_SOURCE[0]%/*}
__dirhatch_switched=${DIRHATCH_SWITCH_DIR-}
__dirhatch_base_uid=${DIRHATCH_BASE_UID:-$UID}
__dirhatch_core=${DIRHATCH_CORE-}
# The prompt marks carry the terminal's token (DIRHATCH_TOKEN): DirHatch types
# into the terminal only after a mark with it, not after one that a program or
# a server printed.
__dirhatch_mark=${DIRHATCH_TOKEN:+;token=$DIRHATCH_TOKEN}
__dirhatch_end=$'\e]133;B'$__dirhatch_mark$'\a'
unset DIRHATCH_SWITCH_DIR
# For bin/sudo and bin/su (see wrap.sh).
export DIRHATCH_BASE_UID=$__dirhatch_base_uid

# DirHatch types " cd ..." (with a leading space) when the panel changes
# folder; keep those commands out of the history.
case ":$HISTCONTROL:" in
  *:ignorespace:* | *:ignoreboth:*) ;;
  *) HISTCONTROL=${HISTCONTROL:+$HISTCONTROL:}ignorespace ;;
esac

# DirHatch's terminal is UTF-8 and sends Alt as ESC. In a locale without
# UTF-8, some versions of bash (3.2 on macOS) would take the bytes of
# non-ASCII letters for Alt+key commands, and a file name could run a command.
bind 'set convert-meta off' 2>/dev/null
bind 'set input-meta on' 2>/dev/null
bind 'set output-meta on' 2>/dev/null

__dirhatch_urlencode() {
  local LC_ALL=C str=$1 out= c i
  for (( i = 0; i < ${#str}; i++ )); do
    c=${str:i:1}
    case $c in
      [a-zA-Z0-9/._~-]) out+=$c ;;
      *)
        # bash 3.2 reports bytes above 127 as negative numbers.
        printf -v c '%d' "'$c"
        printf -v c '%%%02X' $(( c & 255 ))
        out+=$c
        ;;
    esac
  done
  __dirhatch_reply=$out
}

__dirhatch_urlencode "$(id -un 2>/dev/null)"
__dirhatch_user=$__dirhatch_reply

__dirhatch_prompt() {
  local status=$?
  __dirhatch_urlencode "$PWD"
  # The folder (OSC 7), who runs the shell (uid, name, pid), and the start
  # of the prompt (OSC 133 A).
  printf '\e]7;file://%s%s\a\e]6973;user;%s;%s;%s\a' "$HOSTNAME" "$__dirhatch_reply" \
    "$UID" "$__dirhatch_user" "$$"
  # A root shell after sudo or su lends its rights to the file panels, once.
  if [[ -n $__dirhatch_switched && -z $__dirhatch_lent ]]; then
    __dirhatch_lent=1
    if (( UID == 0 && __dirhatch_base_uid != 0 )); then
      sh "$__dirhatch_dir/lend.sh" "$$" "$__dirhatch_base_uid" "$__dirhatch_core"
    fi
  fi
  # `sudo -s` and `su` keep the hooks (see wrap.sh). Before every prompt,
  # in case the user's setup changed PATH after the hooks were loaded.
  [[ :$PATH: == *:"$__dirhatch_dir/bin":* ]] || PATH=$__dirhatch_dir/bin:$PATH
  printf '\e]133;A%s\a' "$__dirhatch_mark"
  # Other prompt commands may rebuild the prompt: mark its end again.
  [[ $PS1 == *"$__dirhatch_end"* ]] || PS1+="\\[$__dirhatch_end\\]"
  return $status
}

# Run last, after anything that rebuilds PS1.
PROMPT_COMMAND="${PROMPT_COMMAND:+$PROMPT_COMMAND; }__dirhatch_prompt"

# The boot script's private folder goes away with the shell, unless the
# user's own setup already uses the EXIT trap.
if [[ -n $__dirhatch_switched && -z $(trap -p EXIT) ]]; then
  trap 'rm -rf -- "$__dirhatch_switched"' EXIT
fi

# A plain `ssh host` (also with -p port or -l user) opens the server in
# DirHatch: the panel connects, and the terminal shows a shell there with
# panel sync. Other ssh commands run as usual, and `command ssh` always runs
# the real ssh. Only in DirHatch's local terminal, and only if ssh is not
# already a function. DIRHATCH_SSH is a random token: it shows DirHatch that
# the request comes from this shell, not from text printed in the terminal.
if [[ -n $DIRHATCH_SSH ]] && ! declare -F ssh >/dev/null; then
  ssh() {
    local args=("$@") dest= user= port=
    while (( $# )); do
      case $1 in
        -p) (( $# >= 2 )) || break; port=$2; shift 2 ;;
        -p?*) port=${1#-p}; shift ;;
        -l) (( $# >= 2 )) || break; user=$2; shift 2 ;;
        -l?*) user=${1#-l}; shift ;;
        -*) break ;;
        *) [[ -z $dest ]] || break; dest=$1; shift ;;
      esac
    done
    if [[ $dest == ssh://* ]]; then
      dest=${dest#ssh://}
      dest=${dest%/}
      if [[ $dest == *:* ]]; then
        port=${dest##*:}
        dest=${dest%:*}
      fi
    fi
    [[ $dest == *@* || -z $user ]] || dest=$user@$dest
    if (( $# == 0 )) && [[ -t 0 && -t 1 && -n $dest && $dest != -* && $dest != *[:/[:space:]]* ]] &&
       [[ $port != *[!0-9]* ]]; then
      dest+=${port:+:$port}
      __dirhatch_urlencode "$dest"
      printf '\e]6973;ssh;%s;%s\a' "$DIRHATCH_SSH" "$__dirhatch_reply"
      printf 'DirHatch: opening %s\n' "$dest"
      return 0
    fi
    command ssh "${args[@]}"
  }
fi
