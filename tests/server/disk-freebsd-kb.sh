#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/server/disk-freebsd-kb.sh
#
# The FreeBSD client sends df -k: sizes in KB, the free column headed "Avail"
# as before. Before, it sent df -H, whose "193G" the server read as 193 --
# atol() stops at the unit -- so an absolute threshold ("DISK / 1000000U",
# free space in the units df prints) went red on a disk with 193 GB free, and
# the graph got the same truncated numbers.
#
# Pinned here, through the real xymond_client in --local --no-update mode: a
# df -k table as FreeBSD prints it, with a "U" threshold on two filesystems,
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
	DISK /backup 1000000U 500000U
EOF

# / has 105467312 KB (about 100 GB) free, far over both levels; /backup
# has 200000 KB, under the panic level.
out=$(printf '%s' "@@client|1755640000|127.0.0.1|fbsd.test|freebsd|freebsd|
[df]
Filesystem    1K-blocks      Used     Avail Capacity  Mounted on
/dev/ada0p2   482797652  10956988 105467312      10%   /
/dev/ada0p3   482797652 361502432 105467312      78%   /usr/home
/dev/da0p1      1000000    800000    200000      80%   /backup
@@
" | env \
	XYMONHOME="$work/home" \
	XYMONTMP="$work" \
	"$XYMOND_CLIENT" --local --no-update --config="$work/analysis.cfg" \
	2>"$work/stderr.log") || fail "xymond_client exited non-zero: $(cat "$work/stderr.log")"

assert_contains "/backup (200000 units free) has reached the PANIC level (500000 units)" "$out" \
	"the free KB of /backup was not read from the Avail column of df -k"
assert_not_contains "&red / (" "$out" \
	"/ has 105467312 KB free: a U threshold of 1000000 must not colour it"
assert_not_contains "&yellow / (" "$out" \
	"/ has 105467312 KB free: a U threshold of 1000000 must not colour it"

pass "xymond reads FreeBSD's df -k in KB, so an absolute disk threshold colours only the filesystem that is short"
