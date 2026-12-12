#!/usr/bin/env bash
# SPDX-License-Identifier: MPL-2.0
#
# Checks that every commit in BASE..HEAD is signed off by its author
# (Developer Certificate of Origin). Usage: check-dco.sh BASE HEAD

set -euo pipefail

if [ $# -ne 2 ]; then
    echo "usage: $0 BASE HEAD" >&2
    exit 2
fi

base="$1"
head="$2"
status=0

for commit in $(git rev-list --no-merges "${base}..${head}"); do
    author="$(git show -s --format='%an <%ae>' "$commit")"
    if ! git show -s --format=%B "$commit" | grep -qiF "Signed-off-by: ${author}"; then
        echo "::error::Commit $(git show -s --format='%h %s' "$commit") has no 'Signed-off-by: ${author}' line."
        status=1
    fi
done

if [ "$status" -ne 0 ]; then
    echo "Sign off your commits with 'git commit -s'. To fix existing commits:"
    echo "  git rebase --signoff ${base} && git push --force-with-lease"
fi
exit "$status"
