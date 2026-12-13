# SPDX-License-Identifier: MPL-2.0
#
# Loads the user's .zprofile (login shells). See .zshenv.

__dirhatch_zdotdir=$ZDOTDIR
ZDOTDIR=$DIRHATCH_USER_ZDOTDIR
[[ -f $ZDOTDIR/.zprofile ]] && source "$ZDOTDIR/.zprofile"
ZDOTDIR=$__dirhatch_zdotdir
