# SPDX-License-Identifier: MPL-2.0
#
# Loads the user's .zshrc, adds the DirHatch hooks, and gives ZDOTDIR back to
# the user. zsh then reads .zlogin (login shells) from the user's folder.
# See .zshenv.

__dirhatch_zdotdir=$ZDOTDIR
ZDOTDIR=$DIRHATCH_USER_ZDOTDIR
[[ -f $ZDOTDIR/.zshrc ]] && source "$ZDOTDIR/.zshrc"
source "$__dirhatch_zdotdir/../dirhatch.zsh"

if [[ -n $DIRHATCH_ZDOTDIR_WAS_SET || $ZDOTDIR != "$HOME" ]]; then
  export ZDOTDIR
else
  unset ZDOTDIR
fi
unset __dirhatch_zdotdir DIRHATCH_USER_ZDOTDIR DIRHATCH_ZDOTDIR_WAS_SET
