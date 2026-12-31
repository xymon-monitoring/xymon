#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/server/downtime-no-testname.sh
#
# When a status is for a host that has a DOWNTIME setting listing specific
# services (not "*"), check_downtime() compares the message's test name against
# each listed service. A message that names no test -- "status HOST COLOR" with
# no ".test" -- has no name to compare; the per-service match is skipped for it,
# while a message that names a test is matched exactly as before. xymond keeps
# answering either way.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"
# shellcheck source=tests/lib/xymond-daemon.sh
. "$(dirname "$0")/../lib/xymond-daemon.sh"

require_bin XYMOND xymond/xymond
require_bin XYMONCLIENT common/xymon
require_shm_segments "$(grep -c 'setup_channel(C_[A-Z_]*, CHAN_MASTER)' "$(find_root)/xymond/xymond.c")"

work=$(mktempdir)
mkdir -p "$work/home/etc" "$work/home/tmp" "$work/home/www"
# web1 is in downtime all day for the named service "conn".
printf 'page test Test\n127.0.0.1 web1 # conn DOWNTIME=conn:*:0000:2359:Maint\n' > "$work/hosts.cfg"

require_cfg XYMONSERVER_CFG xymond/etcfiles/xymonserver.cfg
sed -e 's|^XYMONHOME=.*|XYMONHOME="'"$work"'/home"|' \
    -e 's|^XYMONTMP=.*|XYMONTMP="'"$work"'/home/tmp"|' \
	"$XYMONSERVER_CFG" > "$work/xymonserver.cfg"

P=$(free_port)
"$XYMOND" --no-daemon --listen="127.0.0.1:$P" \
	--hosts="$work/hosts.cfg" --env="$work/xymonserver.cfg" \
	--pidfile="$work/xymond.pid" --checkpoint-file="$work/chk.out" \
	> "$work/xymond.log" 2>&1 &
pid=$!
register_cleanup "stop_process $pid"
for _ in $(seq 1 100); do
	grep -q 'Setup complete' "$work/xymond.log" 2>/dev/null && break
	kill -0 "$pid" 2>/dev/null || fail "xymond did not start: $(cat "$work/xymond.log")"
	sleep 0.1
done

xymon() { XYMON_TIMEOUT=5 "$XYMONCLIENT" "127.0.0.1:$P" "$1" 2>&1 || true; }

# Put something on the board, then send a red status that names no test.
xymon 'status web1.conn green web1 up' >/dev/null
xymon 'status web1 red a status that names no test' >/dev/null
sleep 0.5

# The testless status must have reached get_hts_ip (which logs it as having no
# test name) -- otherwise a dropped message, not the fix, could satisfy the
# liveness check below.
grep -q "No testname 'status web1 red" "$work/xymond.log" \
	|| fail "the testless status never reached get_hts_ip: $(cat "$work/xymond.log")"

# If it was handled, xymond is still answering and the board still carries
# web1.conn; if it was not, there is no answer to read.
assert_contains 'web1|conn' "$(xymon 'xymondboard fields=hostname,testname')" \
	"xymond stopped answering after a status that names no test for a host in downtime"

# Parity: a status that DOES name a test still matches the downtime's named
# service and is put in downtime (blue). This pins that the guard skips the
# comparison only for a missing test name, not for a present one.
xymon 'status web1.conn red conn is red but in downtime' >/dev/null
sleep 0.5
assert_contains 'web1|conn|blue' "$(xymon 'xymondboard fields=hostname,testname,color')" \
	"a red status for a named service in downtime was not put in downtime (blue)"

pass "a status that names no test is handled, and one that names a service in downtime is still matched"
