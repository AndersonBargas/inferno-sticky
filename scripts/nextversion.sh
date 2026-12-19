#!/bin/sh
# The tag of the next automatic release (docs/release.md).
#
#   ./scripts/nextversion.sh [commit]
#
# VERSION holds MAJOR.MINOR; the release is vMAJOR.MINOR.N, N one past the
# highest vMAJOR.MINOR.* tag (0 if there is none).  If the commit already
# carries a vX.Y.Z tag, prints nothing: that commit is released already.
# Needs the tags (git fetch --tags).
set -eu
cd "$(dirname "$0")/.."
commit=${1:-HEAD}

if git tag --points-at "$commit" | grep -Eq '^v[0-9]+\.[0-9]+\.[0-9]+$'; then
	exit 0
fi

base=$(tr -d ' \t\r\n' < VERSION)
case "$base" in
''|*[!0-9.]*|*.*.*|.*|*.) echo "nextversion: VERSION must be MAJOR.MINOR, not '$base'" >&2; exit 1 ;;
*.*) ;;
*) echo "nextversion: VERSION must be MAJOR.MINOR, not '$base'" >&2; exit 1 ;;
esac

last=$(git tag -l "v$base.*" | sed -n "s/^v$(echo "$base" | sed 's/\./\\./g')\.\([0-9][0-9]*\)$/\1/p" | sort -n | tail -1)
if [ -z "$last" ]; then
	echo "v$base.0"
else
	echo "v$base.$((last + 1))"
fi
