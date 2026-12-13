# SPDX-License-Identifier: MPL-2.0
#
# DirHatch shell integration for zsh. It tells the terminal the current folder
# (OSC 7) and where the prompt starts and ends (OSC 133 A and B), so the file
# panel can follow the shell. It also lets the panel change the shell's
# folder without typing a command. It does not change the user's startup
# files.

[[ -n $__dirhatch_hooked ]] && return
typeset -g __dirhatch_hooked=1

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

__dirhatch_precmd() {
  local REPLY
  __dirhatch_urlencode "$PWD"
  # "dirhatch=zle" tells DirHatch it can use the key below to change folder.
  printf '\e]7;file://%s%s\a\e]133;A;dirhatch=zle\a' "$HOST" "$REPLY"
  # Themes may rebuild the prompt before every command: mark its end again.
  [[ $PS1 == *$'\e]133;B\a'* ]] || PS1+=$'%{\e]133;B\a%}'
}

autoload -Uz add-zsh-hook
add-zsh-hook precmd __dirhatch_precmd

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
