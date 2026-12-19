#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/client/xymonlaunch-interval-first-run.sh
#
# A task with an INTERVAL is started when xymonlaunch starts, or at the re-read
# that adds it to the file or enables it, and then not again until its interval
# has passed.
#
# The launcher reads the time from gettimer(), which on a monotonic clock
# counts from boot, and compared it with a last start of 0: a task that had
# never run waited until the machine had been up for its interval. So the
# interval here is ten years, longer than any machine has been up: the task
# starts because it never ran, not because the clock is past its interval.
# Where gettimer() falls back to the wall clock, the old comparison held as
# well, and this test passes with or without the rule.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMONLAUNCH "common/xymonlaunch"

work=$(mktempdir)
cfg="$work/tasks.cfg"
log="$work/launch.log"

# A task that ends at once, counting its starts.
cat >"$work/count.sh" <<'EOF'
#!/bin/sh
echo start >>"$1"
EOF
chmod +x "$work/count.sh"

cat >"$cfg" <<EOF
[first]
	CMD $work/count.sh $work/first
	INTERVAL 3650d
[off]
	DISABLED
	CMD $work/count.sh $work/off
	INTERVAL 3650d
EOF

wait_for() {
	local deadline=$((SECONDS + $1)); shift
	while [ "$SECONDS" -lt "$deadline" ]; do
		if eval "$@"; then return 0; fi
		sleep 0.1
	done
	return 1
}
starts() { if [ -f "$1" ]; then grep -c start "$1"; else echo 0; fi; }

"$XYMONLAUNCH" --config="$cfg" --log="$log" --no-daemon &
launcher=$!
register_cleanup "stop_process $launcher"

# ---- a task that never ran starts at launch -----------------------------------
wait_for 20 '[ "$(starts "$work/first")" -ge 1 ]' \
	|| fail "[first] (INTERVAL 3650d) was not started when xymonlaunch started: $(cat "$log")"

# ---- a task a re-read adds or enables starts then -----------------------------
# The file's time is compared in whole seconds, so the change comes a second
# after the launcher read it. The HUP is safe now: the launcher started a task,
# which it does in its main loop, after its HUP handler is in place.
sleep 1
[ "$(starts "$work/off")" -eq 0 ] || fail "[off] was started while DISABLED"
cat >"$cfg" <<EOF
[first]
	CMD $work/count.sh $work/first
	INTERVAL 3650d
[off]
	CMD $work/count.sh $work/off
	INTERVAL 3650d
[added]
	CMD $work/count.sh $work/added
	INTERVAL 3650d
EOF
kill -HUP "$launcher"
wait_for 20 '[ "$(starts "$work/added")" -ge 1 ]' \
	|| fail "[added] (INTERVAL 3650d), new in the file, was not started after the re-read: $(cat "$log")"
wait_for 20 '[ "$(starts "$work/off")" -ge 1 ]' \
	|| fail "[off] (INTERVAL 3650d), no longer DISABLED, was not started after the re-read: $(cat "$log")"

# ---- and none is started again before its interval ----------------------------
# The launcher makes a pass every five seconds and retries a task no sooner
# than five seconds after its last start: twelve seconds hold two passes in
# which a task whose interval was ignored would have run again.
sleep 12
[ "$(starts "$work/first")" -eq 1 ] \
	|| fail "[first] was started $(starts "$work/first") times within its interval of ten years"
[ "$(starts "$work/added")" -eq 1 ] \
	|| fail "[added] was started $(starts "$work/added") times within its interval of ten years"
[ "$(starts "$work/off")" -eq 1 ] \
	|| fail "[off] was started $(starts "$work/off") times within its interval of ten years"

kill "$launcher" 2>/dev/null || true
wait "$launcher" 2>/dev/null || true

pass "xymonlaunch starts a task with an INTERVAL at launch, or when a re-read adds or enables it, and then waits the interval"
