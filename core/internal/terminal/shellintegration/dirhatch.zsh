# SPDX-License-Identifier: MPL-2.0
#
# DirHatch shell integration for zsh. It tells the terminal the current folder
# (OSC 7) and where the prompt starts and ends (OSC 133 A and B), so the file
# panel can follow the shell. It also lets the panel change the shell's
# folder without typing a command. It does not change the user's startup
# files.

[[ -n $__dirhatch_hooked ]] && return
typeset -g __dirhatch_hooked=1

# The folder with the hook files, and who started this shell: DirHatch
# itself, or the boot script after sudo or su (see switch.sh).
typeset -g __dirhatch_dir=${${(%):-%x}:A:h}
typeset -g __dirhatch_switched=${DIRHATCH_SWITCH_DIR-}
typeset -g __dirhatch_base_uid=${DIRHATCH_BASE_UID:-$UID}
typeset -g __dirhatch_core=${DIRHATCH_CORE-}
typeset -g __dirhatch_lent=
unset DIRHATCH_SWITCH_DIR DIRHATCH_BASE_UID

__dirhatch_urlencode() {
  emulate -L zsh
  local LC_ALL=C str=$1 out= c i
  for (( i = 1; i <= ${#str}; i++ )); do
    c=${str[i]}
    case $c in
      [a-zA-Z0-9/._~-]) out+=$c ;;
      *) printf -v c '%%%02X' "'$c"; out+=$c ;;
    esac
  done
  REPLY=$out
}

__dirhatch_urlencode "$(id -un 2>/dev/null)"
typeset -g __dirhatch_user=$REPLY

__dirhatch_precmd() {
  local REPLY
  __dirhatch_urlencode "$PWD"
  # The folder (OSC 7) and who runs the shell (uid, name, pid).
  printf '\e]7;file://%s%s\a\e]6973;user;%s;%s;%s\a' "$HOST" "$REPLY" \
    "$UID" "$__dirhatch_user" "$$"
  # A root shell after sudo or su lends its rights to the file panels, once.
  if [[ -n $__dirhatch_switched && -z $__dirhatch_lent ]]; then
    __dirhatch_lent=1
    if (( UID == 0 && __dirhatch_base_uid != 0 )); then
      sh "$__dirhatch_dir/lend.sh" "$$" "$__dirhatch_base_uid" "$__dirhatch_core"
    fi
  fi
  # "dirhatch=zle" tells DirHatch it can use the key below to change folder.
  printf '\e]133;A;dirhatch=zle\a'
  # Themes may rebuild the prompt before every command: mark its end again.
  [[ $PS1 == *$'\e]133;B\a'* ]] || PS1+=$'%{\e]133;B\a%}'
}

autoload -Uz add-zsh-hook
add-zsh-hook precmd __dirhatch_precmd

# The boot script's private folder goes away with the shell.
if [[ -n $__dirhatch_switched ]]; then
  __dirhatch_cleanup() { rm -rf -- "$__dirhatch_switched"; }
  add-zsh-hook zshexit __dirhatch_cleanup
fi

# `sudo -s`, `sudo -i`, `sudo su [-]`, and `su [-] [user]` start the new
# shell with these hooks, so panel sync keeps working; a root shell also
# lends its rights to the file panels. switch.sh decides; other commands run
# as usual, and `command sudo` / `command su` always run the real program.
# Not if sudo or su is already a function, or DIRHATCH_SUDO_HOOKS=0.
__dirhatch_switch() {
  emulate -L zsh
  local program=$1 cmd
  shift
  if [[ -t 0 && -t 1 && ${DIRHATCH_SUDO_HOOKS-} != 0 ]] &&
    cmd=$(sh "$__dirhatch_dir/switch.sh" "$__dirhatch_dir" "$__dirhatch_base_uid" \
      "$__dirhatch_core" "$program" "$@" 2>/dev/null) && [[ -n $cmd ]]; then
    eval "$cmd"
  else
    command "$program" "$@"
  fi
}
(( $+functions[sudo] )) || sudo() { __dirhatch_switch sudo "$@"; }
(( $+functions[su] )) || su() { __dirhatch_switch su "$@"; }

# DirHatch sends ESC [5001~, then the folder percent-encoded, then BEL. The
# shell changes folder and redraws its prompt; whatever the user has typed
# stays on the line. (fzf's Alt+C works the same way.)
__dirhatch_cd_widget() {
  emulate -L zsh
  local c encoded= dir f
  while read -rs -t 1 -k 1 c && [[ $c != $'\a' ]]; do
    encoded+=$c
  done
  printf -v dir '%b' "${encoded//\%/\\x}"
  builtin cd -- "$dir" 2>/dev/null || return 0
  for f in $precmd_functions; do
    "$f"
  done
  zle reset-prompt
}
zle -N __dirhatch_cd_widget
for __dirhatch_keymap in emacs viins vicmd; do
  bindkey -M $__dirhatch_keymap '\e[5001~' __dirhatch_cd_widget
done
unset __dirhatch_keymap

# A plain `ssh host` (also with -p port or -l user) opens the server in
# DirHatch: the panel connects, and the terminal shows a shell there with
# panel sync. Other ssh commands run as usual, and `command ssh` always runs
# the real ssh. Only in DirHatch's local terminal, and only if ssh is not
# already a function.
if [[ -n $DIRHATCH_SSH ]] && (( ! $+functions[ssh] )); then
  ssh() {
    emulate -L zsh
    local -a args=("$@")
    local dest= user= port= REPLY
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
      dest=${${dest#ssh://}%/}
      if [[ $dest == *:* ]]; then
        port=${dest##*:}
        dest=${dest%:*}
      fi
    fi
    [[ $dest == *@* || -z $user ]] || dest=$user@$dest
    if (( $# == 0 )) && [[ -t 0 && -t 1 && -n $dest && $dest != -* && $dest != *[:/[:space:]]* ]] &&
       [[ $port != *[^0-9]* ]]; then
      dest+=${port:+:$port}
      __dirhatch_urlencode "$dest"
      printf '\e]6973;ssh;%s\a' "$REPLY"
      print -r -- "DirHatch: opening $dest"
      return 0
    fi
    command ssh "${args[@]}"
  }
fi
