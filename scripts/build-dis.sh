#!/bin/sh
# Compile every versioned .dis in rootimg/ and rootimg-console/ from its
# Limbo source.
#
#   LIMBO=/path/to/limbo ./scripts/build-dis.sh          # all
#   LIMBO=/path/to/limbo ./scripts/build-dis.sh auth/    # only matching dst
#   cd inferno-os/os/reterminal-sticky && make rootfs
#
# The limbo must compute real type signatures (MD5 of the type string, see
# hostbuild/compat.c and docs/limbo-host.md).  The kernel's sysmod.h,
# keyring.h, ... come from the same compiler (hostbuild/gen-headers.sh):
# a .dis and a kernel built with different compilers refuse to link
# ("link typecheck $Sys->create() 54db77d9/0").
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
A=$ROOT/inferno-os/appl
M=$ROOT/inferno-os/module
LIMBO=${LIMBO:-$ROOT/hostbuild/limbo}
ONLY=$1

# source (under appl/)                    destination (under the repository)
LIST='
cmd/sh/sh.b                               rootimg/dis/sh.dis
cmd/bind.b                                rootimg/dis/bind.dis
cmd/cat.b                                 rootimg/dis/cat.dis
cmd/date.b                                rootimg/dis/date.dis
cmd/disk/kfs.b                            rootimg/dis/disk/kfs.dis
cmd/disk/kfscmd.b                         rootimg/dis/disk/kfscmd.dis
cmd/dossrv.b                              rootimg/dis/dossrv.dis
cmd/echo.b                                rootimg/dis/echo.dis
cmd/export.b                              rootimg/dis/export.dis
cmd/ls.b                                  rootimg/dis/ls.dis
cmd/mkdir.b                               rootimg/dis/mkdir.dis
cmd/mount.b                               rootimg/dis/mount.dis
cmd/ns.b                                  rootimg/dis/ns.dis
cmd/rm.b                                  rootimg/dis/rm.dis
cmd/sleeptest.b                           rootimg/dis/sleeptest.dis
cmd/unmount.b                             rootimg/dis/unmount.dis
cmd/wc.b                                  rootimg/dis/wc.dis
bench/bench.b                             rootimg/dis/bench.dis
test/chtest.b                             rootimg/dis/chtest.dis
test/hello.b                              rootimg/dis/hello.dis
test/loadtest.b                           rootimg/dis/loadtest.dis
test/spawntest.b                          rootimg/dis/spawntest.dis
test/termtest.b                           rootimg/dis/termtest.dis
vt/vt.b                                   rootimg/dis/vt.dis
lib/arg.b                                 rootimg/dis/lib/arg.dis
lib/bufio.b                               rootimg/dis/lib/bufio.dis
lib/daytime.b                             rootimg/dis/lib/daytime.dis
lib/dial.b                                rootimg/dis/lib/dial.dis
lib/env.b                                 rootimg/dis/lib/env.dis
lib/filepat.b                             rootimg/dis/lib/filepat.dis
lib/readdir.b                             rootimg/dis/lib/readdir.dis
lib/string.b                              rootimg/dis/lib/string.dis
lib/styx.b                                rootimg/dis/lib/styx.dis
lib/winplace.b                            rootimg/dis/lib/winplace.dis
lib/wmclient.b                            rootimg/dis/lib/wmclient.dis
lib/wmlib.b                               rootimg/dis/lib/wmlib.dis
lib/wmsrv.b                               rootimg/dis/lib/wmsrv.dis
sticky/lib/titlebar.b                     rootimg/dis/lib/titlebar.dis
sticky/lib/tkclient.b                     rootimg/dis/lib/tkclient.dis
sticky/wm/about-orig.b                    rootimg/dis/wm/about-orig.dis
sticky/wm/about.b                         rootimg/dis/wm/about.dis
sticky/wm/sh.b                            rootimg/dis/wm/sh.dis
sticky/wm/toolbar.b                       rootimg/dis/wm/toolbar.dis
sticky/wm/wm.b                            rootimg/dis/wm/wm.dis
sticky/wm/wmlog.b                         rootimg/dis/wm/wmlog.dis
sticky/wm/wmsh.b                          rootimg/dis/wm/wmsh.dis
sticky/wm/wmstart.b                       rootimg/dis/wm/wmstart.dis
tiny/sh.b                                 rootimg-console/dis/sh.dis
cmd/echo.b                                rootimg-console/dis/echo.dis
lib/bufio.b                               rootimg-console/dis/lib/bufio.dis
lib/env.b                                 rootimg-console/dis/lib/env.dis
lib/filepat.b                             rootimg-console/dis/lib/filepat.dis
lib/readdir.b                             rootimg-console/dis/lib/readdir.dis
lib/string.b                              rootimg-console/dis/lib/string.dis
'

echo "$LIST" | while read src dst; do
	[ -n "$src" ] || continue
	case "$dst" in *"$ONLY"*) ;; *) continue;; esac
	mkdir -p "$(dirname "$ROOT/$dst")"
	dir=$(dirname "$A/$src")
	(cd "$dir" && "$LIMBO" -w -I"$M" -I. -o "$ROOT/$dst" "$(basename "$src")")
	echo "$dst"
done
