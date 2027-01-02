#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/server/ifstat-linux-netdev.sh
#
# Which section the Linux backend of xymond_client takes a host's traffic
# from: [netdev], /proc/net/dev, wherever it lists an interface, whether
# ifconfig works or not, and [ifstat], ifconfig's output, where it does not --
# an older client, or a /proc that cannot be read. One of them only, or an
# interface would be recorded twice for the same time.
#
# Driven through the real xymond_client in --local --no-update mode.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMOND_CLIENT xymond/xymond_client

work=$(mktempdir)
mkdir -p "$work/home"
: > "$work/analysis.cfg"

newifc='eth0: flags=4163<UP,BROADCAST,RUNNING,MULTICAST>  mtu 1500
        RX packets 798  bytes 1111 (1.1 KiB)
        TX packets 596  bytes 2222 (2.1 KiB)'
oldifc='eth0      Link encap:Ethernet  HWaddr 02:42:AC:11:00:02
          RX bytes:1111 (1.1 KiB)  TX bytes:2222 (2.1 KiB)'
heading='Inter-|   Receive                                                |  Transmit
 face |bytes    packets errs drop fifo frame compressed multicast|bytes    packets errs drop fifo colls carrier compressed'
netdev="$heading
  eth0: 3333 1 0 0 0 0 0 0 4444 1 0 0 0 0 0 0"

# traffic NAME IFSTAT [NETDEV]: the "data ....ifstat" message made from them;
# without a third argument the client sends no [netdev]
traffic() {
	local out
	out=$({
		printf '@@client|1755640000|127.0.0.1|%s.test|linux|linux|\n' "$1"
		printf '[ifstat]\n'
		if [ -n "$2" ]; then printf '%s\n' "$2"; fi
		if [ $# -gt 2 ]; then printf '[netdev]\n'; fi
		if [ -n "${3:-}" ]; then printf '%s\n' "$3"; fi
		printf '[mdstat]\nnone\n@@\n'
	} | env XYMONHOME="$work/home" XYMONTMP="$work" \
		"$XYMOND_CLIENT" --local --no-update --config="$work/analysis.cfg" \
		2>"$work/stderr.log") || fail "xymond_client exited non-zero: $(cat "$work/stderr.log")"
	sed -n "/^data $1,test\\.ifstat/,/^\$/p" <<<"$out"
}

for ifc in "$newifc" "$oldifc" "" "ifconfig: something is wrong"; do
	got=$(traffic netdev "$ifc" "$netdev")
	assert_contains "eth0: 3333" "$got" "[netdev] is not reported beside this [ifstat]: '$ifc'"
	assert_not_contains "1111" "$got" "ifconfig's counters are reported as well as [netdev]"
done

got=$(traffic older "$newifc")
assert_contains "bytes 1111" "$got" "a client that sends no [netdev] is no longer reported"
got=$(traffic older "$oldifc")
assert_contains "RX bytes:1111" "$got" "a client with an old ifconfig and no [netdev] is no longer reported"
got=$(traffic empty "$newifc" "")
assert_contains "bytes 1111" "$got" "with an empty [netdev], ifconfig's counters are not used"
got=$(traffic nolines "$newifc" "$heading")
assert_contains "bytes 1111" "$got" "with a [netdev] that lists no interface, ifconfig's counters are not used"

pass "xymond_client takes Linux traffic from /proc/net/dev, and from ifconfig where a client does not send it"
