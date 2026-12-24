# The guest side of the soak test (scripts/soak-qemu.py, docs/soak.md).
#
# This is Inferno sh, not /bin/sh: the harness types it into /tmp/soak
# through the shell window and runs it there.  It opens and closes the
# programs of the start menu and walks Virgil's pages, round after round,
# and at the end of each round, with everything closed again, says so on
# the kernel console (the UART), where the harness reads the memory.
#
# The harness sets, in lines before these:
#   hold    seconds each program stays open
#   board   seconds on Virgil's Board page (it rereads /dev every second)
#   settle  seconds of rest before the reading
#   steps   the steps of a round, from the names at the end of this file
load std
c='#c/cons'
fn say { echo soak: $* > $c }

# one program: start it, let it draw, then kill every process group that
# was not there before (programs put themselves in a group of their own,
# and some hand over to a new process at once, so $apid is not enough).
# This is the path a crash or the menu's "kill" takes.  A program with
# no group left by then died on its own, which is a failure.
fn app {
	a=$*
	say open $a
	old=`{ps | awk '{print $2}'}
	{pctl newpgrp; $a} &
	sleep $hold
	found=no
	for t in `{ps | awk '{print $2 "." $1}'} {
		(g q)=${split . $t}
		or {~ $g $old} {
			found=yes
			and {ftest -e /prog/$q/ctl} {echo killgrp > /prog/$q/ctl}
		}
	}
	and {~ $found no} {say gone $a}
	sleep 3
}

# Virgil, opened by the harness with a tap on the tray and then driven
# through /chan/virgil; it closes the way its own Close button does
fn vopen {
	say tap tray
	sleep 8
	or {ftest -e /chan/virgil} {say virgil from the shell; wm/virgil &; sleep 8}
}
fn vclose {
	echo close > /chan/virgil
	sleep 5
}
fn page {
	echo go $1 > /chan/virgil
	sleep $2
	echo back > /chan/virgil
	sleep 2
}
fn vpages {
	for pg in theme scale power charge sound zone apps {
		page $pg 4
	}
}
fn vboard {
	say open board
	page about $board
}
fn vwallpaper {
	say open wallpaper
	echo go wall > /chan/virgil
	sleep 4
	for w in 0 1 none {
		echo wall $w > /chan/virgil
		sleep 10
	}
}

# the steps of a round, by the names --steps takes
fn memory { app wm/memory }
fn todo { app wm/todo }
fn about { app wm/about-orig }
fn shell { app wm/sh }
fn editor { app acme }
fn keyboard { say tap keyboard; sleep 14 }
fn virgil { vopen; vpages; vboard; vwallpaper; vclose }
fn pages { vopen; vpages; vclose }
fn board { vopen; vboard; vclose }
fn wallpaper { vopen; vwallpaper; vclose }
fn nothing { sleep $hold }

# The Log window keeps the last lines of the kernel console, and this
# script writes there: fill it first, so that it is as full in the
# first reading as in the last
for i in `{seq 1 300} {
	say fill $i
}
say start
while {~ 1 1} {
	say round
	for s in $steps {
		$s
	}
	say settle
	sleep $settle
	say idle
	ps > $c
	say pools
	cat /dev/memory > $c
	and {ftest -e /dev/memtags} {say tags; cat /dev/memtags > $c}
	and {ftest -e /dev/memarenas} {say arenas; cat /dev/memarenas > $c}
	say end
}
