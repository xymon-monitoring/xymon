#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/client/stop-waits-for-launcher.sh
#
# "stop" in runclient.sh and xymon.sh sent xymonlaunch SIGTERM and returned
# at once. xymonlaunch waits up to 30 seconds for its tasks to exit, so a
# "restart" -- stop, then start at once for runclient.sh, after 10 seconds for
# xymon.sh -- started the next launcher and its tasks beside the old ones
# still stopping. Both now wait for xymonlaunch to exit, up to 35 seconds.
#
# Each script runs from a scratch copy, xymon.sh generated from its .DIST as
# the Makefile does, against the pidfile it reads:
#   real     the built xymonlaunch, as a daemon, with a task that takes 3
#            seconds to exit: when stop returns, the task is gone;
#   zombie   a launcher that has exited but that nothing reaps, as under a
#            container's PID 1 that never waits: stop returns at once;
#   stubborn a stand-in that ignores SIGTERM: stop still returns, after the
#            bound, says the launcher is still stopping, and fails; restart
#            and start, which stop it first, then start nothing beside it.
#            The four run at the same time, so the bound is paid once.
#            xymon.sh removes the pidfile before waiting, and one written
#            meanwhile, by a start, survives its stop;
#   window   a pidfile rewritten by a start between xymon.sh's signal and
#            its removal of the file is left alone;
#   race     a start that finds a launcher stops it first, and that stop now
#            waits: a launcher started meanwhile, by another start, is left
#            running, with its pidfile, and none is started beside it.
# The Debian init scripts, which stop through start-stop-daemon, are run the
# same way as the real case where their own dependencies are.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMONLAUNCH "common/xymonlaunch"

ROOT=$(find_root)
work=$(mktempdir)
host=stop.example
me=$(id -un)

# runclient.sh reads $XYMONCLIENTHOME/logs/clientlaunch.<host>.pid, with
# XYMONCLIENTHOME the directory it runs from.
mkdir -p "$work/client/logs"
cp "$ROOT/client/runclient.sh" "$work/client/runclient.sh"
clientpid="$work/client/logs/clientlaunch.$host.pid"

# xymon.sh reads @XYMONRUNDIR@/xymonlaunch.pid and refuses to run as anyone
# but @XYMONUSER@.
mkdir -p "$work/run"
sed -e "s|@XYMONRUNDIR@|$work/run|g" -e "s|@XYMONUSER@|$me|g" \
	-e "s|@XYMONHOME@|$work|g" -e "s|@XYMONLOGDIR@|$work|g" -e "s|@RUNTIMEDEFS@||g" \
	"$ROOT/xymond/xymon.sh.DIST" >"$work/xymon.sh"
chmod +x "$work/xymon.sh"	# start runs "$0 stop"
serverpid="$work/run/xymonlaunch.pid"

runclient() { sh "$work/client/runclient.sh" --hostname="$host" stop 2>&1; }
xymonsh() { sh "$work/xymon.sh" stop 2>&1; }

wait_for() {
	local deadline=$((SECONDS + $1)); shift
	while [ "$SECONDS" -lt "$deadline" ]; do
		if eval "$@"; then return 0; fi
		sleep 0.2
	done
	return 1
}

# ---- the real xymonlaunch, with a task that takes 3 seconds to exit ----------
# real NAME PIDFILE -- start xymonlaunch as a daemon writing PIDFILE, running a
# task that exits 3 seconds after SIGTERM; sets TASK to the task's pid.
real() {
	# Named, not $1 and $2: wait_for evaluates its condition in its own frame.
	local name=$1 lpid=$2
	cat >"$work/$1.sh" <<EOF
#!/bin/sh
trap 'sleep 3; echo done >"$work/$1.done"; exit 0' TERM
echo ready >"$work/$1.ready"
while :; do sleep 1; done
EOF
	chmod +x "$work/$1.sh"
	printf '[%s]\n\tCMD %s\n\tPIDFILE %s\n' "$1" "$work/$1.sh" "$work/$1.pid" >"$work/$1.cfg"
	"$XYMONLAUNCH" --config="$work/$1.cfg" --log="$work/$1.log" --pidfile="$2"
	wait_for 20 '[ -s "$lpid" ]' || fail "xymonlaunch never wrote its pidfile: $(cat "$work/$1.log" 2>/dev/null)"
	register_cleanup "stop_process -KILL $(cat "$2")"
	wait_for 20 '[ -s "$work/$name.pid" ]' || fail "xymonlaunch never started its task $1: $(cat "$work/$1.log")"
	register_cleanup "stop_process -KILL $(cat "$work/$1.pid")"
	wait_for 20 '[ -s "$work/$name.ready" ]' || fail "the task $1 never set its trap"
	TASK=$(cat "$work/$1.pid")
}

real ctask "$clientpid"
out=$(runclient)
[ -e "$work/ctask.done" ] && ! kill -0 "$TASK" 2>/dev/null \
	|| fail "runclient.sh stop returned while xymonlaunch's task (pid $TASK) was still stopping: a restart would start the next one beside it: $out"
assert_contains "Xymon client stopped" "$out" "runclient.sh stop did not report the client stopped"

real stask "$serverpid"
out=$(xymonsh)
[ -e "$work/stask.done" ] && ! kill -0 "$TASK" 2>/dev/null \
	|| fail "xymon.sh stop returned while xymonlaunch's task (pid $TASK) was still stopping: a restart would start the next one beside it: $out"
assert_contains "Xymon stopped" "$out" "xymon.sh stop did not report Xymon stopped"

# ---- a launcher that has exited, left a zombie -------------------------------
# zombie PIDFILE -- a process that exits at once under a parent that never
# reaps it (sleep, exec'd in place of the shell that forked it), its pid in
# PIDFILE. Skips the case when ps cannot tell this system's zombies apart.
zombie() {
	local zpid=$1
	sh -c '(exit 0) & echo $! >"$1"; exec sleep 60' sh "$1" &
	register_cleanup "stop_process -KILL $!"
	wait_for 5 '[ -s "$zpid" ] && ! process_running "$(cat "$zpid")"'
}

zcases=0
if zombie "$clientpid"; then
	start=$SECONDS
	out=$(runclient)
	[ $((SECONDS - start)) -le 5 ] \
		|| fail "runclient.sh stop waited $((SECONDS - start))s on a launcher that had exited, left a zombie: $out"
	assert_contains "Xymon client stopped" "$out" "runclient.sh stop did not take a zombie launcher for stopped"
	zcases=$((zcases + 1))
fi
if zombie "$serverpid"; then
	start=$SECONDS
	out=$(xymonsh)
	[ $((SECONDS - start)) -le 5 ] \
		|| fail "xymon.sh stop waited $((SECONDS - start))s on a launcher that had exited, left a zombie: $out"
	assert_contains "Xymon stopped" "$out" "xymon.sh stop did not take a zombie launcher for stopped"
	zcases=$((zcases + 1))
fi

# ---- a launcher that ignores SIGTERM ------------------------------------------
# stubborn NAME PIDFILE -- a stand-in for xymonlaunch that ignores SIGTERM,
# its pid in PIDFILE once the trap is set.
stubborn() {
	cat >"$work/$1.sh" <<EOF
#!/bin/sh
trap '' TERM
echo ready >"$work/$1.ready"
while :; do sleep 1; done
EOF
	chmod +x "$work/$1.sh"
	"$work/$1.sh" >/dev/null 2>&1 &
	register_cleanup "stop_process -KILL $!"
	echo $! >"$2"
	local name=$1
	wait_for 10 '[ -s "$work/$name.ready" ]' || fail "the stand-in $1 never set its trap"
}

# Every verb that stops a running launcher, each from a home of its own so
# that the four wait at once and the bound is paid once: restart and start, of
# both scripts. A stop that gives up fails, and none of them starts a launcher
# beside the one still stopping. bin/xymonlaunch, under each home, records
# being run.
launchstub() {
	mkdir -p "$(dirname "$1")"
	printf '#!/bin/sh\necho launched >>"%s.ran"\n' "$1" >"$1"
	chmod +x "$1"
}
mkdir -p "$work/client/tmp" "$work/client2/logs" "$work/client2/tmp" "$work/run2" "$work/home2"
cp "$ROOT/client/runclient.sh" "$work/client2/runclient.sh"
sed -e "s|@XYMONRUNDIR@|$work/run2|g" -e "s|@XYMONUSER@|$me|g" \
	-e "s|@XYMONHOME@|$work/home2|g" -e "s|@XYMONLOGDIR@|$work|g" -e "s|@RUNTIMEDEFS@||g" \
	"$ROOT/xymond/xymon.sh.DIST" >"$work/xymon2.sh"
chmod +x "$work/xymon2.sh"
client2pid="$work/client2/logs/clientlaunch.$host.pid"
server2pid="$work/run2/xymonlaunch.pid"
for b in "$work/client/bin/xymonlaunch" "$work/client2/bin/xymonlaunch" \
	"$work/bin/xymonlaunch" "$work/home2/bin/xymonlaunch"; do
	launchstub "$b"
done

stubborn cstubborn "$clientpid"
stubborn c2stubborn "$client2pid"
stubborn sstubborn "$serverpid"
stubborn s2stubborn "$server2pid"
start=$SECONDS
sh "$work/client/runclient.sh" --hostname="$host" restart >"$work/crestart.out" 2>&1 &
c=$!
sh "$work/client2/runclient.sh" --hostname="$host" start >"$work/cstart.out" 2>&1 &
c2=$!
sh "$work/xymon.sh" restart >"$work/srestart.out" 2>&1 &
s=$!
sh "$work/xymon2.sh" start >"$work/sstart.out" 2>&1 &
s2=$!
# A start run while xymon.sh waits writes its own pidfile: stop removed the
# old one before waiting, and must not remove the new one on its way out.
wait_for 10 '[ ! -e "$serverpid" ]' \
	|| fail "xymon.sh stop kept the pidfile while waiting: a start run meanwhile would have its own removed"
echo successor >"$serverpid"
for v in "$c:runclient.sh restart:crestart:client" "$c2:runclient.sh start:cstart:client" \
	"$s:xymon.sh restart:srestart:server" "$s2:xymon.sh start:sstart:server"; do
	pid=${v%%:*}; rest=${v#*:}; what=${rest%%:*}; rest=${rest#*:}; out=${rest%%:*}
	rc=0; wait "$pid" || rc=$?
	[ "$rc" -ne 0 ] || fail "$what succeeded while the launcher it stopped was still stopping: $(cat "$work/$out.out")"
	assert_contains "still stopping after 35 seconds" "$(cat "$work/$out.out")" \
		"$what did not say the launcher was still stopping"
	assert_contains "beside the one still stopping" "$(cat "$work/$out.out")" \
		"$what did not say why it did not start"
done
took=$((SECONDS - start))
[ "$took" -ge 30 ] || fail "stop gave up on a launcher still running after ${took}s, before xymonlaunch's own 30 seconds"
[ "$took" -le 60 ] || fail "stop waited ${took}s for a launcher that ignores SIGTERM: it must give up"
for b in "$work/client/bin/xymonlaunch" "$work/client2/bin/xymonlaunch" \
	"$work/bin/xymonlaunch" "$work/home2/bin/xymonlaunch"; do
	[ ! -e "$b.ran" ] || fail "a launcher was started beside one still stopping ($b)"
done
assert_equal "successor" "$(cat "$serverpid" 2>/dev/null || true)" \
	"xymon.sh stop removed, after its wait, the pidfile a start had written meanwhile"
rm -f "$serverpid" "$clientpid"

# ---- a pidfile rewritten between the signal and its removal ------------------
# xymon.sh stop removes the pidfile right after signalling, but only while it
# still names the launcher signalled: a start run in between writes its own
# there. That window is made certain here: cat and rm, first on PATH, write a
# successor's pid into the pidfile the first time stop calls either after its
# own first read -- whichever it calls first.
mkdir -p "$work/shim"
for t in cat rm; do
	real=$(command -v "$t")
	cat >"$work/shim/$t" <<EOF
#!/bin/sh
n=\$(( \$(/bin/cat "$work/shim/count" 2>/dev/null || echo 0) + 1 ))
echo \$n >"$work/shim/count"
if [ "\$n" -ge 2 ] && [ ! -e "$work/shim/done" ]; then
	: >"$work/shim/done"
	echo successor >"$serverpid"
fi
exec "$real" "\$@"
EOF
	chmod +x "$work/shim/$t"
done
cat >"$work/quick.sh" <<EOF
#!/bin/sh
trap 'exit 0' TERM
echo ready >"$work/quick.ready"
while :; do sleep 1; done
EOF
chmod +x "$work/quick.sh"
"$work/quick.sh" >/dev/null 2>&1 &
register_cleanup "stop_process -KILL $!"
echo $! >"$serverpid"
wait_for 10 '[ -s "$work/quick.ready" ]' || fail "the stand-in quick never set its trap"
out=$(PATH="$work/shim:$PATH" sh "$work/xymon.sh" stop 2>&1)
[ -e "$work/shim/done" ] || fail "the test never wrote the successor's pidfile: stop called neither cat nor rm after its first read"
assert_equal "successor" "$(cat "$serverpid" 2>/dev/null || true)" \
	"xymon.sh stop removed a pidfile that a start had rewritten after the signal: that launcher is left untracked"
assert_contains "Xymon stopped" "$out" "xymon.sh stop did not report Xymon stopped"
rm -f "$serverpid"

# ---- a start run while another start waits on its stop -----------------------
# start stops a running launcher first, and that stop now waits. A second
# start run meanwhile finds no launcher and starts one: the first must then
# leave it, and its pidfile, alone rather than start another beside it.
# bin/xymonlaunch, under each script's home, records being run.
mkdir -p "$work/bin" "$work/client/bin" "$work/client/tmp"
for b in "$work/bin/xymonlaunch" "$work/client/bin/xymonlaunch"; do
	printf '#!/bin/sh\necho launched >>"%s.ran"\n' "$b" >"$b"
	chmod +x "$b"
done

# startrace NAME PIDFILE LAUNCHER CMD... -- an old launcher that, like
# xymonlaunch, removes PIDFILE on SIGTERM and exits 3 seconds later; CMD (a
# start) run in the background; once the old launcher has its SIGTERM, a live
# successor's pid written to PIDFILE, as a second start would. The second
# allowed first covers xymon.sh's own rm of the pidfile, which follows its
# kill at once; the stop it is part of lasts 3.
startrace() {
	local name=$1 pf=$2 stub=$3
	shift 3
	cat >"$work/$name.sh" <<EOF
#!/bin/sh
trap 'rm -f "$pf"; echo term >"$work/$name.term"; sleep 3; exit 0' TERM
echo ready >"$work/$name.ready"
while :; do sleep 1; done
EOF
	chmod +x "$work/$name.sh"
	"$work/$name.sh" >/dev/null 2>&1 &
	local old=$!
	register_cleanup "stop_process -KILL $old"
	wait_for 10 '[ -s "$work/$name.ready" ]' || fail "the old launcher for $name never set its trap"
	echo "$old" >"$pf"
	sleep 60 &
	local succ=$!
	register_cleanup "stop_process -KILL $succ"
	"$@" >"$work/$name.out" 2>&1 &
	local st=$!
	wait_for 10 '[ -s "$work/$name.term" ]' \
		|| fail "start never stopped the old launcher for $name: $(cat "$work/$name.out")"
	sleep 1
	echo "$succ" >"$pf"
	wait "$st" || fail "start failed when another start had run meanwhile ($name): $(cat "$work/$name.out")"
	[ ! -e "$stub.ran" ] \
		|| fail "start launched xymonlaunch beside the one a start had launched meanwhile ($name): $(cat "$work/$name.out")"
	assert_equal "$succ" "$(cat "$pf" 2>/dev/null || true)" \
		"start removed or replaced the pidfile of the launcher a start had launched meanwhile ($name)"
	assert_contains "started meanwhile (xymonlaunch PID $succ)" "$(cat "$work/$name.out")" \
		"start did not say a launcher had been started meanwhile ($name)"
}

startrace crace "$clientpid" "$work/client/bin/xymonlaunch" \
	sh "$work/client/runclient.sh" --hostname="$host" start
startrace srace "$serverpid" "$work/bin/xymonlaunch" sh "$work/xymon.sh" start

# ---- the Debian init scripts -------------------------------------------------
# They stop through start-stop-daemon, which waited 5 seconds and then killed
# xymonlaunch in the middle of its own wait, leaving its tasks to run on. Run
# from a copy whose PIDFILE and DAEMON name the built xymonlaunch, with a task
# that takes 8 seconds to exit: when stop returns, the task is gone. Only
# where the scripts' own dependencies are.
debcases=0
if command -v start-stop-daemon >/dev/null 2>&1 && [ -r /lib/lsb/init-functions ]; then
	: >"$work/init-common.sh"
	launch=$(cd "$(dirname "$XYMONLAUNCH")" && pwd)/$(basename "$XYMONLAUNCH")
	for init in xymon xymon-client; do
		sed -e "s|^PIDFILE=.*|PIDFILE=$work/run/$init.init.pid|" \
			-e "s|^DAEMON=.*|DAEMON=$launch|" \
			-e "s|/usr/share/xymon/init-common.sh|$work/init-common.sh|" \
			"$ROOT/debian/$init.init" >"$work/$init.init"
		cat >"$work/d$init.sh" <<EOF
#!/bin/sh
trap 'sleep 8; echo done >"$work/d$init.done"; exit 0' TERM
echo ready >"$work/d$init.ready"
while :; do sleep 1; done
EOF
		chmod +x "$work/d$init.sh"
		printf '[d%s]\n\tCMD %s\n\tPIDFILE %s\n' "$init" "$work/d$init.sh" "$work/d$init.pid" >"$work/d$init.cfg"
		"$launch" --config="$work/d$init.cfg" --log="$work/d$init.log" --pidfile="$work/run/$init.init.pid"
		dpid="$work/run/$init.init.pid"
		wait_for 20 '[ -s "$dpid" ]' || fail "xymonlaunch never wrote its pidfile for $init.init"
		register_cleanup "stop_process -KILL $(cat "$dpid")"
		wait_for 20 '[ -s "$work/d$init.pid" ] && [ -s "$work/d$init.ready" ]' \
			|| fail "the task for $init.init never started: $(cat "$work/d$init.log")"
		task=$(cat "$work/d$init.pid")
		register_cleanup "stop_process -KILL $task"
		out=$(sh "$work/$init.init" stop 2>&1) || true
		[ -e "$work/d$init.done" ] && ! kill -0 "$task" 2>/dev/null \
			|| fail "debian/$init.init stop returned while xymonlaunch's task (pid $task) was still stopping: it killed xymonlaunch before its wait ended: $out"
		debcases=$((debcases + 1))
	done
fi

what="runclient.sh and xymon.sh stop wait for xymonlaunch and its tasks to exit, fail after 35 seconds saying so, start nothing beside a launcher still stopping, and leave a successor's pidfile"
missing=""
[ "$zcases" -eq 2 ] || missing="the zombie launcher (ps cannot tell a zombie here)"
[ "$debcases" -eq 2 ] || missing="${missing:+$missing; }the Debian init scripts (no start-stop-daemon or /lib/lsb/init-functions)"
if [ -z "$missing" ]; then
	pass "$what; a zombie launcher counts as stopped; the Debian init scripts wait too"
else
	pass_partial "$what" "not checked: $missing"
fi
