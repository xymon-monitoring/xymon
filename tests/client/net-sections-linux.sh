#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/client/net-sections-linux.sh
#
# The network sections xymonclient-linux.sh sends beside ifconfig's, from the
# kernel and iproute2, so that a host without net-tools is still reported.
#
# Pinned on those blocks of the script, run with stubs for the tools:
#   - [ifstat] is ifconfig's output and nothing else, so an older server reads
#     what it always did;
#   - [netdev] is /proc/net/dev, [ipaddr] "ip addr" and [iproute] "ip route",
#     each as printed, with ifconfig on the host or not;
#   - without ip, [hostname-I] is "hostname -I" in place of those two, and is
#     empty where hostname is missing or refuses the option;
#   - none of it writes to the client's log.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

SCRIPT="${XYMONCLIENT_LINUX:-$(find_root)/client/xymonclient-linux.sh}"
[ -f "$SCRIPT" ] || skip "$SCRIPT missing"

work=$(mktempdir)
mkdir "$work/bin"

# The script names ifconfig by its path, which only root could remove here.
sed -n '/^echo "\[ifstat\]"/,/^# Report mdstat/p' "$SCRIPT" | sed '$d' \
	| sed "s#/sbin/ifconfig#$work/bin/ifconfig#g" > "$work/net.sh"
grep -q '^echo "\[ifstat\]"' "$work/net.sh" || fail "the [ifstat] block is gone from $SCRIPT, or renamed"
grep -q "$work/bin/ifconfig" "$work/net.sh" || fail "[ifstat] no longer runs /sbin/ifconfig, which this test stubs"

stub() { printf '#!/bin/sh\n%s\n' "$2" > "$work/bin/$1"; chmod +x "$work/bin/$1"; }
stub ip 'echo "ip $*"'
stub cat 'echo "cat $*"'
stub ifconfig 'echo "ifconfig ran"'
stub hostname 'echo "hostname $*"'
sh=$(command -v sh)
run() { PATH="$work/bin" "$sh" "$work/net.sh" 2>"$work/err"; }

new="[netdev]
cat /proc/net/dev
[ipaddr]
ip addr
[iproute]
ip route"

out=$(run) || fail "the block exits non-zero: $(cat "$work/err")"
assert_equal "[ifstat]
ifconfig ran
$new" "$out" "with ifconfig, its output is not alone in [ifstat], or the other sections are not as printed"
assert_equal "" "$(cat "$work/err")" "with ifconfig, the block writes to the client's log"

rm "$work/bin/ifconfig"
out=$(run) || fail "the block exits non-zero without ifconfig: $(cat "$work/err")"
assert_equal "[ifstat]
$new" "$out" "without ifconfig, the kernel's and ip's sections are not sent"
assert_equal "" "$(cat "$work/err")" "without ifconfig, the block writes to the client's log"

rm "$work/bin/ip"
out=$(run) || fail "the block exits non-zero without ip: $(cat "$work/err")"
assert_equal "[ifstat]
[netdev]
cat /proc/net/dev
[hostname-I]
hostname -I" "$out" "without ip, the addresses hostname knows are not sent"
assert_equal "" "$(cat "$work/err")" "without ip, the block writes to the client's log"

for case in refuses missing; do
	if [ "$case" = refuses ]; then
		stub hostname 'echo "hostname: unrecognized option: I" >&2; exit 1'
	else
		rm "$work/bin/hostname"
	fi
	out=$(run) || :
	assert_equal "[ifstat]
[netdev]
cat /proc/net/dev
[hostname-I]" "$out" "hostname $case: [hostname-I] should be empty"
	assert_equal "" "$(cat "$work/err")" "hostname $case: the block writes to the client's log"
done

pass "a Linux client sends /proc/net/dev, ip addr and ip route beside ifconfig's output, or without it, and hostname -I where ip is missing"
