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
cmd/ps.b                                  rootimg/dis/ps.dis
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
cmd/wifi.b                                rootimg/dis/wifi.dis
cmd/mic.b                                 rootimg/dis/mic.dis
cmd/blefs.b                               rootimg/dis/blefs.dis
cmd/blesim.b                              rootimg/dis/blesim.dis
bench/bench.b                             rootimg/dis/bench.dis
bench/jitcheck.b                          rootimg/dis/jitcheck.dis
bench/jitload.b                           rootimg/dis/jitload.dis
test/chtest.b                             rootimg/dis/chtest.dis
test/hello.b                              rootimg/dis/hello.dis
test/floattest.b                          rootimg/dis/floattest.dis
test/loadtest.b                           rootimg/dis/loadtest.dis
test/spawntest.b                          rootimg/dis/spawntest.dis
test/ssltest.b                            rootimg/dis/ssltest.dis
lib/aan.b                                 rootimg/dis/lib/aan.dis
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
sticky/lib/wmclient.b                     rootimg/dis/lib/wmclient.dis
lib/wmlib.b                               rootimg/dis/lib/wmlib.dis
lib/wmsrv.b                               rootimg/dis/lib/wmsrv.dis
sticky/lib/titlebar.b                     rootimg/dis/lib/titlebar.dis
sticky/lib/tkclient.b                     rootimg/dis/lib/tkclient.dis
sticky/wm/about-orig.b                    rootimg/dis/wm/about-orig.dis
sticky/wm/about.b                         rootimg/dis/wm/about.dis
sticky/wm/sh.b                            rootimg/dis/wm/sh.dis
sticky/wm/toolbar.b                       rootimg/dis/wm/toolbar.dis
sticky/settings/sysset.b                  rootimg/dis/lib/sysset.dis
sticky/cmd/power.b                        rootimg/dis/power.dis
sticky/cmd/charge.b                       rootimg/dis/charge.dis
sticky/cmd/scale.b                        rootimg/dis/scale.dis
sticky/cmd/sound.b                        rootimg/dis/sound.dis
sticky/cmd/timesync.b                     rootimg/dis/timesync.dis
sticky/cmd/sysinit.b                      rootimg/dis/sysinit.dis
sticky/wm/wm.b                            rootimg/dis/wm/wm.dis
sticky/wm/wmlog.b                         rootimg/dis/wm/wmlog.dis
sticky/wm/wmsh.b                          rootimg/dis/wm/wmsh.dis
sticky/wm/wmstart.b                       rootimg/dis/wm/wmstart.dis
sticky/wm/keyboard.b                      rootimg/dis/wm/keyboard.dis
sticky/lib/theme.b                        rootimg/dis/lib/theme.dis
sticky/lib/wifinet.b                      rootimg/dis/lib/wifinet.dis
sticky/lib/https.b                        rootimg/dis/lib/https.dis
sticky/lib/sysupdate.b                    rootimg/dis/lib/sysupdate.dis
sticky/lib/sdcard.b                       rootimg/dis/lib/sdcard.dis
sticky/lib/wallpaper.b                    rootimg/dis/lib/wallpaper.dis
lib/readpng.b                             rootimg/dis/lib/readpng.dis
lib/readjpg.b                             rootimg/dis/lib/readjpg.dis
lib/readgif.b                             rootimg/dis/lib/readgif.dis
sticky/settings/virgil.b                  rootimg/dis/wm/virgil.dis
sticky/wm/todo.b                          rootimg/dis/wm/todo.dis
sticky/wm/power.b                         rootimg/dis/wm/power.dis
# authentication, factotum and ndb (docs/auth.md)
cmd/getauthinfo.b                         rootimg/dis/getauthinfo.dis
cmd/listen.b                              rootimg/dis/listen.dis
cmd/styxlisten.b                          rootimg/dis/styxlisten.dis
# cpu: remote execution (docs/cpu.md)
cmd/cpu.b                                 rootimg/dis/cpu.dis
cmd/auxi/rstyxd.b                         rootimg/dis/auxi/rstyxd.dis
cmd/auxi/cpuslave.b                       rootimg/dis/auxi/cpuslave.dis
cmd/auth/createsignerkey.b                rootimg/dis/auth/createsignerkey.dis
cmd/auth/changelogin.b                    rootimg/dis/auth/changelogin.dis
cmd/auth/dsagen.b                         rootimg/dis/auth/dsagen.dis
cmd/auth/getpk.b                          rootimg/dis/auth/getpk.dis
cmd/auth/keyfs.b                          rootimg/dis/auth/keyfs.dis
cmd/auth/keysrv.b                         rootimg/dis/auth/keysrv.dis
cmd/auth/logind.b                         rootimg/dis/auth/logind.dis
cmd/auth/mkauthinfo.b                     rootimg/dis/auth/mkauthinfo.dis
cmd/auth/passwd.b                         rootimg/dis/auth/passwd.dis
cmd/auth/rsagen.b                         rootimg/dis/auth/rsagen.dis
cmd/auth/signer.b                         rootimg/dis/auth/signer.dis
cmd/auth/factotum/factotum.b              rootimg/dis/auth/factotum.dis
cmd/auth/factotum/feedkey.b               rootimg/dis/auth/feedkey.dis
cmd/auth/factotum/rpc.b                   rootimg/dis/auth/rpc.dis
cmd/auth/factotum/proto/authquery.b       rootimg/dis/auth/proto/authquery.dis
cmd/auth/factotum/proto/infauth.b         rootimg/dis/auth/proto/infauth.dis
cmd/auth/factotum/proto/p9any.b           rootimg/dis/auth/proto/p9any.dis
cmd/auth/factotum/proto/pass.b            rootimg/dis/auth/proto/pass.dis
cmd/auth/factotum/proto/rsa.b             rootimg/dis/auth/proto/rsa.dis
cmd/auth/factotum/proto/keyreps.b         rootimg/dis/lib/spki/keyreps.dis
cmd/ndb/query.b                           rootimg/dis/ndb/query.dis
cmd/ndb/mkhash.b                          rootimg/dis/ndb/mkhash.dis
# service discovery: cs, mDNS/DNS-SD and the registry (docs/mdns.md)
cmd/ndb/cs.b                              rootimg/dis/ndb/cs.dis
cmd/ndb/dns.b                             rootimg/dis/ndb/dns.dis
cmd/ndb/dnsquery.b                        rootimg/dis/ndb/dnsquery.dis
cmd/ndb/csquery.b                         rootimg/dis/ndb/csquery.dis
cmd/ndb/mdns.b                            rootimg/dis/ndb/mdns.dis
cmd/ndb/mdnsquery.b                       rootimg/dis/ndb/mdnsquery.dis
cmd/ndb/registry.b                        rootimg/dis/ndb/registry.dis
cmd/ndb/regquery.b                        rootimg/dis/ndb/regquery.dis
lib/attrdb.b                              rootimg/dis/lib/attrdb.dis
lib/attrhash.b                            rootimg/dis/lib/attrhash.dis
lib/auth.b                                rootimg/dis/lib/auth.dis
lib/auth9.b                               rootimg/dis/lib/auth9.dis
lib/factotum.b                            rootimg/dis/lib/factotum.dis
lib/login.b                               rootimg/dis/lib/login.dis
lib/msgio.b                               rootimg/dis/lib/msgio.dis
lib/oldauth.b                             rootimg/dis/lib/oldauth.dis
lib/rand.b                                rootimg/dis/lib/rand.dis
lib/random.b                              rootimg/dis/lib/random.dis
lib/sexprs.b                              rootimg/dis/lib/sexprs.dis
lib/ssl.b                                 rootimg/dis/lib/ssl.dis
lib/styxpersist.b                         rootimg/dis/lib/styxpersist.dis
lib/styxservers.b                         rootimg/dis/lib/styxservers.dis
lib/encoding/base16.b                     rootimg/dis/lib/encoding/base16.dis
lib/encoding/base64.b                     rootimg/dis/lib/encoding/base64.dis
lib/spki/spki.b                           rootimg/dis/lib/spki/spki.dis
lib/styxconv/new2old.b                    rootimg/dis/lib/styxconv/new2old.dis
lib/styxconv/ostyx.b                      rootimg/dis/lib/styxconv/ostyx.dis
tiny/sh.b                                 rootimg-console/dis/sh.dis
cmd/echo.b                                rootimg-console/dis/echo.dis
lib/bufio.b                               rootimg-console/dis/lib/bufio.dis
lib/env.b                                 rootimg-console/dis/lib/env.dis
lib/filepat.b                             rootimg-console/dis/lib/filepat.dis
lib/readdir.b                             rootimg-console/dis/lib/readdir.dis
lib/string.b                              rootimg-console/dis/lib/string.dis
# acme (the wm toolbar starts it)
acme/acme.b                               rootimg/dis/acme.dis
acme/acme.b                               rootimg/dis/acme/acme.dis
acme/buff.b                               rootimg/dis/acme/buff.dis
acme/col.b                                rootimg/dis/acme/col.dis
acme/dat.b                                rootimg/dis/acme/dat.dis
acme/disk.b                               rootimg/dis/acme/disk.dis
acme/ecmd.b                               rootimg/dis/acme/ecmd.dis
acme/edit.b                               rootimg/dis/acme/edit.dis
acme/elog.b                               rootimg/dis/acme/elog.dis
acme/exec.b                               rootimg/dis/acme/exec.dis
acme/file.b                               rootimg/dis/acme/file.dis
acme/frame.b                              rootimg/dis/acme/frame.dis
acme/fsys.b                               rootimg/dis/acme/fsys.dis
acme/graph.b                              rootimg/dis/acme/graph.dis
acme/gui.b                                rootimg/dis/acme/gui.dis
acme/look.b                               rootimg/dis/acme/look.dis
acme/regx.b                               rootimg/dis/acme/regx.dis
acme/row.b                                rootimg/dis/acme/row.dis
acme/scrl.b                               rootimg/dis/acme/scrl.dis
acme/styxaux.b                            rootimg/dis/acme/styxaux.dis
acme/text.b                               rootimg/dis/acme/text.dis
acme/time.b                               rootimg/dis/acme/time.dis
acme/util.b                               rootimg/dis/acme/util.dis
acme/wind.b                               rootimg/dis/acme/wind.dis
acme/xfid.b                               rootimg/dis/acme/xfid.dis
# IP (docs/network.md)
cmd/ip/dhcp.b                             rootimg/dis/ip/dhcp.dis
cmd/ip/ping.b                             rootimg/dis/ip/ping.dis
cmd/netstat.b                             rootimg/dis/netstat.dis
lib/dhcpclient.b                          rootimg/dis/lib/dhcpclient.dis
lib/ip.b                                  rootimg/dis/lib/ip.dis
lib/ipattr.b                              rootimg/dis/lib/ipattr.dis
# cftunnel, the Cloudflare Tunnel client (docs/cftunnel.md)
cmd/cftunnel/cftunnel.b                   rootimg/dis/cftunnel.dis
cmd/cftunnel/h2.b                         rootimg/dis/cftunnel/h2.dis
cmd/cftunnel/hpack.b                      rootimg/dis/cftunnel/hpack.dis
cmd/cftunnel/cftls.b                      rootimg/dis/lib/cftls.dis
cmd/cftunnel/quic.b                       rootimg/dis/cftunnel/quic.dis
lib/capnp.b                               rootimg/dis/lib/capnp.dis
lib/json.b                                rootimg/dis/lib/json.dis
# charon, the web browser (docs/charon.md)
charon/charon.b                           rootimg/dis/charon.dis
charon/build.b                            rootimg/dis/charon/build.dis
charon/chutils.b                          rootimg/dis/charon/chutils.dis
charon/cookiesrv.b                        rootimg/dis/charon/cookiesrv.dis
charon/css.b                              rootimg/dis/charon/css.dis
charon/ctype.b                            rootimg/dis/charon/ctype.dis
charon/date.b                             rootimg/dis/charon/date.dis
charon/event.b                            rootimg/dis/charon/event.dis
charon/file.b                             rootimg/dis/charon/file.dis
charon/ftp.b                              rootimg/dis/charon/ftp.dis
charon/gui.b                              rootimg/dis/charon/gui.dis
charon/http.b                             rootimg/dis/charon/http.dis
charon/img.b                              rootimg/dis/charon/img.dis
charon/layout.b                           rootimg/dis/charon/layout.dis
charon/lex.b                              rootimg/dis/charon/lex.dis
charon/url.b                              rootimg/dis/charon/url.dis
lib/strinttab.b                           rootimg/dis/lib/strinttab.dis
lib/dialog.b                              rootimg/dis/lib/dialog.dis
lib/cfg.b                                 rootimg/dis/lib/cfg.dis
lib/convcs/convcs.b                       rootimg/dis/lib/convcs/convcs.dis
lib/convcs/8bit_stob.b                    rootimg/dis/lib/convcs/8bit_stob.dis
lib/convcs/cp_btos.b                      rootimg/dis/lib/convcs/cp_btos.dis
lib/convcs/cp_stob.b                      rootimg/dis/lib/convcs/cp_stob.dis
lib/convcs/utf8_btos.b                    rootimg/dis/lib/convcs/utf8_btos.dis
lib/convcs/utf8_stob.b                    rootimg/dis/lib/convcs/utf8_stob.dis
lib/convcs/utf16_btos.b                   rootimg/dis/lib/convcs/utf16_btos.dis
lib/convcs/utf16_stob.b                   rootimg/dis/lib/convcs/utf16_stob.dis
# neofetch: the Inferno flame and the state of the device
sticky/neofetch/neofetch.b                rootimg/dis/neofetch.dis
# wm and libraries
wm/memory.b                               rootimg/dis/wm/memory.dis
lib/plumbmsg.b                            rootimg/dis/lib/plumbmsg.dis
lib/timers.b                              rootimg/dis/lib/timers.dis
lib/workdir.b                             rootimg/dis/lib/workdir.dis
# utilitarios de texto, arquivos e processos (docs/utilitarios.md)
cmd/grep.b                                rootimg/dis/grep.dis
cmd/sed.b                                 rootimg/dis/sed.dis
cmd/tail.b                                rootimg/dis/tail.dis
cmd/sort.b                                rootimg/dis/sort.dis
cmd/uniq.b                                rootimg/dis/uniq.dis
cmd/tr.b                                  rootimg/dis/tr.dis
cmd/diff.b                                rootimg/dis/diff.dis
cmd/cmp.b                                 rootimg/dis/cmp.dis
cmd/xd.b                                  rootimg/dis/xd.dis
cmd/strings.b                             rootimg/dis/strings.dis
cmd/cp.b                                  rootimg/dis/cp.dis
cmd/mv.b                                  rootimg/dis/mv.dis
cmd/du.b                                  rootimg/dis/du.dis
cmd/touch.b                               rootimg/dis/touch.dis
cmd/chmod.b                               rootimg/dis/chmod.dis
cmd/pwd.b                                 rootimg/dis/pwd.dis
cmd/basename.b                            rootimg/dis/basename.dis
cmd/cleanname.b                           rootimg/dis/cleanname.dis
cmd/tee.b                                 rootimg/dis/tee.dis
cmd/mc.b                                  rootimg/dis/mc.dis
cmd/kill.b                                rootimg/dis/kill.dis
cmd/sleep.b                               rootimg/dis/sleep.dis
cmd/test.b                                rootimg/dis/test.dis
cmd/gzip.b                                rootimg/dis/gzip.dis
cmd/gunzip.b                              rootimg/dis/gunzip.dis
cmd/webgrab.b                             rootimg/dis/webgrab.dis
cmd/sh/std.b                              rootimg/dis/sh/std.dis
cmd/sh/expr.b                             rootimg/dis/sh/expr.dis
cmd/sh/string.b                           rootimg/dis/sh/string.dis
lib/regex.b                               rootimg/dis/lib/regex.dis
lib/names.b                               rootimg/dis/lib/names.dis
lib/url.b                                 rootimg/dis/lib/url.dis
lib/deflate.b                             rootimg/dis/lib/deflate.dis
lib/inflate.b                             rootimg/dis/lib/inflate.dis
cmd/cd.b                                  rootimg/dis/cd.dis
cmd/cal.b                                 rootimg/dis/cal.dis
cmd/comm.b                                rootimg/dis/comm.dis
cmd/dd.b                                  rootimg/dis/dd.dis
cmd/env.b                                 rootimg/dis/env.dis
cmd/fmt.b                                 rootimg/dis/fmt.dis
cmd/freq.b                                rootimg/dis/freq.dis
cmd/ftest.b                               rootimg/dis/ftest.dis
cmd/look.b                                rootimg/dis/look.dis
cmd/md5sum.b                              rootimg/dis/md5sum.dis
cmd/sha1sum.b                             rootimg/dis/sha1sum.dis
cmd/sum.b                                 rootimg/dis/sum.dis
cmd/newer.b                               rootimg/dis/newer.dis
cmd/p.b                                   rootimg/dis/p.dis
cmd/read.b                                rootimg/dis/read.dis
cmd/xargs.b                               rootimg/dis/xargs.dis
cmd/tsort.b                               rootimg/dis/tsort.dis
cmd/zeros.b                               rootimg/dis/zeros.dis
cmd/time.b                                rootimg/dis/time.dis
cmd/bytes.b                               rootimg/dis/bytes.dis
cmd/dial.b                                rootimg/dis/dial.dis
cmd/import.b                              rootimg/dis/import.dis
cmd/mntgen.b                              rootimg/dis/mntgen.dis
cmd/memfs.b                               rootimg/dis/memfs.dis
cmd/tarfs.b                               rootimg/dis/tarfs.dis
cmd/lstar.b                               rootimg/dis/lstar.dis
cmd/gettar.b                              rootimg/dis/gettar.dis
cmd/puttar.b                              rootimg/dis/puttar.dis
cmd/telnet.b                              rootimg/dis/telnet.dis
cmd/whois.b                               rootimg/dis/whois.dis
cmd/uuencode.b                            rootimg/dis/uuencode.dis
cmd/uudecode.b                            rootimg/dis/uudecode.dis
cmd/unicode.b                             rootimg/dis/unicode.dis
cmd/ramfile.b                             rootimg/dis/ramfile.dis
cmd/tokenize.b                            rootimg/dis/tokenize.dis
cmd/pause.b                               rootimg/dis/pause.dis
cmd/styxchat.b                            rootimg/dis/styxchat.dis
cmd/logfile.b                             rootimg/dis/logfile.dis
cmd/fcp.b                                 rootimg/dis/fcp.dis
cmd/runas.b                               rootimg/dis/runas.dis
cmd/randpass.b                            rootimg/dis/randpass.dis
cmd/crypt.b                               rootimg/dis/crypt.dis
lib/crc.b                                 rootimg/dis/lib/crc.dis
lib/nametree.b                            rootimg/dis/lib/nametree.dis
lib/styxlib.b                             rootimg/dis/lib/styxlib.dis
# do InferNode (docs/utilitarios.md)
cmd/cut.b                                 rootimg/dis/cut.dis
cmd/edit.b                                rootimg/dis/edit.dis
cmd/getline.b                             rootimg/dis/getline.dis
cmd/esort.b                               rootimg/dis/esort.dis
cmd/pipefile.b                            rootimg/dis/pipefile.dis
cmd/localcron.b                           rootimg/dis/localcron.dis
cmd/newuser.b                             rootimg/dis/newuser.dis
cmd/history.b                             rootimg/dis/history.dis
# ponto flutuante: soft-float e Math no kernel (docs/float.md)
cmd/calc.b                                rootimg/dis/calc.dis
cmd/units.b                               rootimg/dis/units.dis
cmd/fc.b                                  rootimg/dis/fc.dis
cmd/iostats.b                             rootimg/dis/iostats.dis
cmd/awk.b                                 rootimg/dis/awk.dis
cmd/seq.b                                 rootimg/dis/seq.dis
'

echo "$LIST" | while read src dst; do
	case "$src" in ""|"#"*) continue;; esac
	case "$dst" in *"$ONLY"*) ;; *) continue;; esac
	mkdir -p "$(dirname "$ROOT/$dst")"
	dir=$(dirname "$A/$src")
	(cd "$dir" && ROOT="$ROOT/inferno-os" "$LIMBO" -w -I"$M" -I. -o "$ROOT/$dst" "$(basename "$src")")
	echo "$dst"
done
