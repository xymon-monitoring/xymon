#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/server/memory-netbsd-actual.sh
#
# The NetBSD backend of xymond_client (xymond/client/netbsd.c) reads the
# client's [meminfo] section, which client/netbsd-meminfo.c writes:
#
#   Total:      physical memory, in megabytes
#   Free:       free pages, in megabytes
#   Actual:     Total minus the free, file and executable pages: the memory
#               in use once the page cache the kernel reclaims on demand is
#               left out. Optional: clients before this change do not send it.
#   Swaptotal:  configured swap, in megabytes
#   Swapused:   swap in use, in megabytes
#
# Pinned here, by driving the real xymond_client in --local --no-update mode
# (statuses print to stdout instead of being sent):
#
#   - a client that sends "Actual:" gets an Actual/Virtual row of Actual over
#     Total, and MEMACT colours it; Real/Physical stays Total minus Free
#   - a client without "Actual:", as every NetBSD client before this change,
#     keeps Real/Physical and Swap/Page and shows no Actual/Virtual row

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMOND_CLIENT xymond/xymond_client

work=$(mktempdir)
mkdir -p "$work/home"

# Host "new": 1024M in all, 40M free (984M physical used, 96%: the page cache
# fills what is free), 300M actual (29%), swap 64M of 512M (12%). MEMACT 20 90
# puts actual at yellow. Host "old": the same without the "Actual:" line.
cat >"$work/analysis.cfg" <<'EOF'
MEMPHYS 101 101
MEMACT 20 90
EOF

out=$(printf '%s' '@@client|1755640000|127.0.0.1|new.test|netbsd|netbsd|
[meminfo]
Total:1024
Free:40
Actual:300
Swaptotal:512
Swapused:64
@@
@@client|1755640000|127.0.0.1|old.test|netbsd|netbsd|
[meminfo]
Total:1024
Free:40
Swaptotal:512
Swapused:64
@@
' | env \
	XYMONHOME="$work/home" \
	XYMONTMP="$work" \
	"$XYMOND_CLIENT" --local --no-update --config="$work/analysis.cfg" \
	2>"$work/stderr.log") || fail "xymond_client exited non-zero: $(cat "$work/stderr.log")"

new=$(printf '%s\n' "$out" | sed -n '/^status new,test\.memory /,/^$/p')
old=$(printf '%s\n' "$out" | sed -n '/^status old,test\.memory /,/^$/p')
[ -n "$new" ] || fail "no memory status for new.test in: $out"
[ -n "$old" ] || fail "no memory status for old.test in: $out"

# With "Actual:": three rows, the actual one coloured by MEMACT.
assert_match 'status new,test\.memory yellow ' "$new" \
	"the memory column did not go yellow on 29% actual against MEMACT 20 90"
assert_match '&green Real/Physical +984M +1024M +96%' "$new" \
	"Real/Physical is not Total minus Free over Total"
assert_match '&yellow Actual/Virtual +300M +1024M +29%' "$new" \
	"Actual/Virtual is not the client's Actual: over Total, or MEMACT 20 90 did not colour it"
assert_match '&green Swap/Page +64M +512M +12%' "$new" \
	"Swap/Page is not Swapused over Swaptotal"

# Without "Actual:": as before this change, no Actual/Virtual row.
assert_match 'status old,test\.memory green ' "$old" \
	"a client without an Actual: line did not stay green"
assert_match '&green Real/Physical +984M +1024M +96%' "$old" \
	"Real/Physical changed for a client without an Actual: line"
assert_not_contains 'Actual/Virtual' "$old" \
	"a client without an Actual: line got an Actual/Virtual row"
assert_match '&green Swap/Page +64M +512M +12%' "$old" \
	"Swap/Page changed for a client without an Actual: line"

pass "NetBSD memory status shows Actual/Virtual from the client's Actual: line, and none without it"
