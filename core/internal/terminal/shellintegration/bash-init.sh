# SPDX-License-Identifier: MPL-2.0
#
# DirHatch starts bash with --init-file pointing here, instead of the files
# bash would read itself. Load those files the same way bash would, then add
# the DirHatch hooks.

if [[ -n $DIRHATCH_LOGIN ]]; then
  unset DIRHATCH_LOGIN
  [[ -f /etc/profile ]] && source /etc/profile
  for __dirhatch_file in ~/.bash_profile ~/.bash_login ~/.profile; do
    if [[ -f $__dirhatch_file ]]; then
      source "$__dirhatch_file"
      break
    fi
  done
  unset __dirhatch_file
else
  [[ -f ~/.bashrc ]] && source ~/.bashrc
fi

source "${BASH_SOURCE[0]%/*}/dirhatch.bash"
