#!/bin/sh
# After scripts/build-all.sh: the files the build regenerates and that are
# versioned must come out identical to the committed ones.  A difference
# means a .dis (or a root FS table) was committed from another compiler,
# from stale sources, or not committed at all.
#
#   ./scripts/build-all.sh && ./scripts/check-tree.sh
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

PATHS="rootimg rootimg-console inferno-os/os/*/rootfs-*.c inferno-os/os/*/rootfs-*.h"
# shellcheck disable=SC2086
# worktree against the index (so a staged merge counts as committed), plus
# files git does not know yet
CHANGED=$(git status --porcelain --untracked-files=all -- $PATHS | grep -v '^. ' || true)
if [ -n "$CHANGED" ]; then
	echo "check-tree: the build changed versioned files:" >&2
	echo "$CHANGED" >&2
	echo >&2
	echo "check-tree: diff of the .dis (strings), first files:" >&2
	echo "$CHANGED" | awk '{print $2}' | grep '\.dis$' | head -5 | while read -r f; do
		echo "--- $f" >&2
		git diff --stat -- "$f" >&2 || true
	done
	echo >&2
	echo "check-tree: rebuild with ./scripts/docker-build.sh and commit the result (docs/build.md)" >&2
	exit 1
fi
echo "check-tree: the .dis and the root FS tables match the sources"
