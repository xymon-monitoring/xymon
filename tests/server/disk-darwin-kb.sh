#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/server/disk-darwin-kb.sh
#
# The macOS client sends df -P -k: sizes in KB, the free column headed
# "Available". Before, it sent df -P -H, whose "103G" the server read as 103 --
# atol() stops at the unit -- so an absolute threshold ("DISK / 1000000U",
# free space in the units df prints) went red on a disk with 103 GB free, and
# the graph got the same truncated numbers.
#
# Pinned here, through the real xymond_client in --local --no-update mode: a
# df -P -k table as macOS prints it, with a "U" threshold on two filesystems,
# colours only the one whose free KB is under it, and names that figure.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMOND_CLIENT xymond/xymond_client

work=$(mktempdir)
mkdir -p "$work/home"
cat > "$work/analysis.cfg" <<'EOF'
HOST=%.*
	DISK / 1000000U 500000U
	DISK /Volumes/Data 1000000U 500000U
EOF

# / has 105467312 KB (about 100 GB) free, far over both levels; /Volumes/Data
# has 200000 KB, under the panic level.
out=$(printf '%s' "@@client|1755640000|127.0.0.1|mac.test|darwin|darwin|
[df]
Filesystem      1024-blocks      Used Available Capacity  Mounted on
/dev/disk3s1s1    482797652  10956988 105467312      10%   /
/dev/disk3s5      482797652 361502432 105467312      78%   /System/Volumes/Data
/dev/disk6s1        1000000    800000    200000      80%   /Volumes/Data
@@
" | env \
	XYMONHOME="$work/home" \
	XYMONTMP="$work" \
	"$XYMOND_CLIENT" --local --no-update --config="$work/analysis.cfg" \
	2>"$work/stderr.log") || fail "xymond_client exited non-zero: $(cat "$work/stderr.log")"

assert_contains "/Volumes/Data (200000 units free) has reached the PANIC level (500000 units)" "$out" \
	"the free KB of /Volumes/Data was not read from the Available column of df -P -k"
assert_not_contains "&red / (" "$out" \
	"/ has 105467312 KB free: a U threshold of 1000000 must not colour it"
assert_not_contains "&yellow / (" "$out" \
	"/ has 105467312 KB free: a U threshold of 1000000 must not colour it"

pass "xymond reads macOS's df -P -k in KB, so an absolute disk threshold colours only the filesystem that is short"
