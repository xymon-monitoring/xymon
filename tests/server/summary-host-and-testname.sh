#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/server/summary-host-and-testname.sh
#
# A summary message is stored under the pseudo-host "summary", and its text is
# "summary HOST.TEST COLOR ...". xymond handled it specially: it took HOST as
# sent -- a comment said it "will always be summary", but nothing checked it --
# and skipped the new-test-name check that every other message gets. So a
# summary naming a real host updated that host's status, and a summary could
# introduce a test name holding any character.
#
# xymond now accepts a summary only when HOST is "summary", and checks its test
# name as it checks the rest, allowing the dot a summary label uses. A summary
# for another host, and one whose test name has a character outside the set,
# are refused; an ordinary "summary summary.LABEL" is still stored, dotted
# label included.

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
printf 'page test Test\n127.0.0.1 web1 # conn\n' > "$work/hosts.cfg"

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

# Refused: a summary naming a real host, and a summary test name with a
# character outside the set.
xymon 'summary web1.probe green a summary pointing at a real host' >/dev/null
xymon 'summary summary.ev$(cmd) green a summary with a bad test name' >/dev/null
# Stored: an ordinary summary, and one with the dotted label a summary uses.
xymon 'summary summary.plainlabel green an ordinary summary' >/dev/null
xymon 'summary summary.mac.dc2552 green a summary with a dotted label' >/dev/null
sleep 0.5

assert_not_contains 'a summary pointing at a real host' "$(xymon 'xymondlog web1.probe')" \
	"a summary naming web1 updated web1's status"
grep -q "Summary for host 'web1'" "$work/xymond.log" \
	|| fail "a summary naming web1 was not refused: $(cat "$work/xymond.log")"

assert_not_contains 'a summary with a bad test name' "$(xymon 'xymondlog summary.ev$(cmd)')" \
	"a summary test name with a '\$' was stored"
grep -q "Invalid new testname 'ev\$(cmd)'" "$work/xymond.log" \
	|| fail "a summary test name with a '\$' was not refused: $(cat "$work/xymond.log")"

assert_contains 'an ordinary summary' "$(xymon 'xymondlog summary.plainlabel')" \
	"an ordinary summary was not stored"
# xymondlog splits HOST.TEST at the last dot, so a dotted label is read off the
# board, where the stored host and test name stand in their own fields.
board=$(xymon 'xymondboard fields=hostname,testname')
assert_contains 'summary|mac.dc2552' "$board" \
	"a summary with a dotted label was not stored"

pass "a summary is kept only for the summary host and with a checked test name, dotted label included"
