# SPDX-License-Identifier: MPL-2.0
#
# DirHatch starts zsh with ZDOTDIR set to this folder. Each file here loads
# the user's own file of the same name, so the user's setup works as usual.
# .zshrc then adds the DirHatch hooks and gives ZDOTDIR back to the user.

__dirhatch_zdotdir=$ZDOTDIR
ZDOTDIR=${DIRHATCH_USER_ZDOTDIR:-$HOME}
[[ -f $ZDOTDIR/.zshenv ]] && source "$ZDOTDIR/.zshenv"
# The user's .zshenv may choose another ZDOTDIR: use that one from now on.
DIRHATCH_USER_ZDOTDIR=$ZDOTDIR
ZDOTDIR=$__dirhatch_zdotdir
