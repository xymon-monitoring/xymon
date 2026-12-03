#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/client/xymonlaunch-stop-waits.sh
#
# On SIGTERM xymonlaunch signals its tasks and used to exit at once, without
# waiting for them (#1081). What waits for that exit takes it for the end of
# the stop -- systemd under KillMode=process -- so a task still finishing,
# xymond writing its checkpoint, ran beside the one started next. It now
# waits for its tasks, up to 30 seconds, and then exits without them.
#
# What starts the next xymonlaunch may not wait for this one -- a start run by
# hand meanwhile, an installed script older than the shipped ones -- so the
# next one can write the --pidfile while this one still waits. It therefore
# removes that file before waiting, not on its way out, where it would remove
# the next one's.
#
# Two tasks, each in a launcher of its own:
#   slow     finishes 3 seconds after SIGTERM: xymonlaunch exits only once
#            it has, so by then the task is gone and its marker written;
#   stubborn ignores SIGTERM: xymonlaunch still exits, after the bound, says
#            so in its log, and leaves the task running. While it waits, its
#            --pidfile is already gone, and one written then is still there
#            once it has exited.
# A --pidfile that names another launcher when it stops is not removed at all:
# the next one may have written it before this one got to it.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMONLAUNCH "common/xymonlaunch"

work=$(mktempdir)

wait_for() {
	local deadline=$((SECONDS + $1)); shift
	while [ "$SECONDS" -lt "$deadline" ]; do
		if eval "$@"; then return 0; fi
		sleep 0.2
	done
	return 1
}

# ---- a task that takes time to stop -----------------------------------------
cat >"$work/slow.sh" <<EOF
#!/bin/sh
trap 'sleep 3; echo done >"$work/slow.done"; exit 0' TERM
echo ready >"$work/slow.ready"
while :; do sleep 1; done
EOF
chmod +x "$work/slow.sh"
printf '[slow]\n\tCMD %s\n\tPIDFILE %s\n' "$work/slow.sh" "$work/slow.pid" >"$work/slow.cfg"

# Its --pidfile already names another launcher when it stops, as when the next
# one has written it before this one got to remove it: it must stay.
echo successor >"$work/early.pid"
"$XYMONLAUNCH" --config="$work/slow.cfg" --no-daemon --pidfile="$work/early.pid" >"$work/slow.log" 2>&1 &
launcher=$!
register_cleanup "stop_process $launcher; pkill -f ${work}/slow.sh 2>/dev/null || true"
# The pidfile is written as the task is forked, before it has set its trap:
# a SIGTERM sent then would kill it at once. Its own marker says it is ready.
wait_for 20 '[ -s "$work/slow.pid" ] && [ -s "$work/slow.ready" ]' || fail "the slow task never started: $(cat "$work/slow.log")"
task=$(cat "$work/slow.pid")

kill -TERM "$launcher"
wait_for 20 '! kill -0 "$launcher" 2>/dev/null' || fail "xymonlaunch did not stop: $(cat "$work/slow.log")"
[ -e "$work/slow.done" ] \
	|| fail "xymonlaunch exited before its task had finished stopping, so a restart would start the next one beside it"
! kill -0 "$task" 2>/dev/null \
	|| fail "the slow task (pid $task) was still running when xymonlaunch exited"
assert_equal "successor" "$(cat "$work/early.pid" 2>/dev/null || true)" \
	"xymonlaunch removed a --pidfile that no longer named it: the next launcher's"

# ---- a task that ignores SIGTERM ---------------------------------------------
cat >"$work/stubborn.sh" <<EOF
#!/bin/sh
trap '' TERM
echo ready >"$work/stubborn.ready"
while :; do sleep 1; done
EOF
chmod +x "$work/stubborn.sh"
printf '[stubborn]\n\tCMD %s\n\tPIDFILE %s\n' "$work/stubborn.sh" "$work/stubborn.pid" >"$work/stubborn.cfg"

"$XYMONLAUNCH" --config="$work/stubborn.cfg" --no-daemon --pidfile="$work/launcher.pid" >"$work/stubborn.log" 2>&1 &
launcher=$!
register_cleanup "stop_process $launcher; pkill -KILL -f ${work}/stubborn.sh 2>/dev/null || true"
wait_for 20 '[ -s "$work/stubborn.pid" ] && [ -s "$work/stubborn.ready" ]' || fail "the stubborn task never started: $(cat "$work/stubborn.log")"
task=$(cat "$work/stubborn.pid")
# With --no-daemon nothing writes the --pidfile: it is the parent of the
# daemon that does. Written here, as that parent would have.
echo "$launcher" >"$work/launcher.pid"

start=$SECONDS
kill -TERM "$launcher"
# The wait lasts 30 seconds here, so there is time to see the pidfile go
# and to write the next launcher's in its place.
wait_for 10 '[ ! -e "$work/launcher.pid" ]' \
	|| fail "xymonlaunch kept its --pidfile while waiting for its tasks: removed on the way out, it would be the next launcher's"
kill -0 "$launcher" 2>/dev/null \
	|| fail "xymonlaunch exited within $((SECONDS - start))s, without waiting for the task that ignored SIGTERM"
echo successor >"$work/launcher.pid"
wait_for 60 '! kill -0 "$launcher" 2>/dev/null' \
	|| fail "xymonlaunch never exited while a task ignored SIGTERM: $(cat "$work/stubborn.log")"
took=$((SECONDS - start))
[ "$took" -ge 25 ] || fail "xymonlaunch exited after ${took}s, without waiting for the task that ignored SIGTERM"
assert_contains "Tasks still running 30 seconds after SIGTERM" "$(cat "$work/stubborn.log")" \
	"xymonlaunch did not log that it exited with a task still running"
kill -0 "$task" 2>/dev/null \
	|| fail "the task that ignored SIGTERM is gone: the bound must leave it running, not kill it"
assert_equal "successor" "$(cat "$work/launcher.pid" 2>/dev/null || true)" \
	"xymonlaunch removed, on its way out, a --pidfile written while it was waiting: the next launcher's"

pass "xymonlaunch waits for its tasks to exit when stopped, exits without one that ignores SIGTERM after 30 seconds, and leaves the next launcher's pidfile alone"
