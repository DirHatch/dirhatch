# SPDX-License-Identifier: MPL-2.0
#
# DirHatch shell integration for bash (3.2 and newer). It tells the terminal
# the current folder (OSC 7) and where the prompt starts and ends (OSC 133 A
# and B), so the file panel can follow the shell. It does not change the
# user's startup files.

[[ -n $__dirhatch_hooked ]] && return
__dirhatch_hooked=1

# DirHatch types " cd ..." (with a leading space) when the panel changes
# folder; keep those commands out of the history.
case ":$HISTCONTROL:" in
  *:ignorespace:* | *:ignoreboth:*) ;;
  *) HISTCONTROL=${HISTCONTROL:+$HISTCONTROL:}ignorespace ;;
esac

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

__dirhatch_prompt() {
  local status=$?
  __dirhatch_urlencode "$PWD"
  printf '\e]7;file://%s%s\a\e]133;A\a' "$HOSTNAME" "$__dirhatch_reply"
  # Other prompt commands may rebuild the prompt: mark its end again.
  [[ $PS1 == *$'\e]133;B\a'* ]] || PS1+=$'\[\e]133;B\a\]'
  return $status
}

# Run last, after anything that rebuilds PS1.
PROMPT_COMMAND="${PROMPT_COMMAND:+$PROMPT_COMMAND; }__dirhatch_prompt"
