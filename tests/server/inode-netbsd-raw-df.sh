#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/server/inode-netbsd-raw-df.sh
#
# The NetBSD client no longer reshapes df -i: it sends the table as df prints
# it (see #1066). NetBSD names its inode columns iUsed, iAvail and %iCap -- not
# the iused/ifree/%iused the other BSD clients send -- so the NetBSD handler
# asks for both spellings ("ifree|iAvail", "%iused|%iCap"). This pins that the
# server reads NetBSD's native columns by name and reshapes to canonical, with
# itotal = iUsed + iAvail; it fails if the handler knows only the reshaped names.
#
# Driven through the real xymond_client in --local --no-update mode.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMOND_CLIENT xymond/xymond_client

work=$(mktempdir)
mkdir -p "$work/home"
: > "$work/analysis.cfg"

# Real NetBSD df -i header: the disk capacity is "%Cap", the inode one "%iCap".
# They differ only by one letter, so this also pins that the server picks the
# inode column by its whole name, not the shorter disk one at field 5 (81%).
out=$(printf '%s' "@@client|1755640000|127.0.0.1|nbsd.test|netbsd|netbsd|
[inode]
Filesystem   512-blocks     Used     Avail %Cap  iUsed  iAvail %iCap Mounted on
/dev/ld0a       3837980  2953852    692232  81%  41013  218057   15% /
@@
" | env \
	XYMONHOME="$work/home" \
	XYMONTMP="$work" \
	"$XYMOND_CLIENT" --local --no-update --config="$work/analysis.cfg" \
	2>"$work/stderr.log") || fail "xymond_client exited non-zero: $(cat "$work/stderr.log")"

# The order and the values are what is pinned here; the rows are padded into a
# table (tests/server/inode-canonical-normalize.sh pins that), so the blanks
# between two columns are squeezed before the rows are compared.
out=$(tr -s ' ' <<<"$out")

assert_contains "Filesystem itotal iused ifree %iused Mounted on" "$out" \
	"the raw NetBSD df -i was not re-emitted in the canonical inode layout"
assert_contains "/dev/ld0a 259070 41013 218057 15% /" "$out" \
	"NetBSD's iUsed/iAvail/%iCap columns were not read by name (iUsed+iAvail=259070, %iCap=15%)"

pass "xymond reads NetBSD's native iUsed/iAvail/%iCap inode columns by name and re-emits canonical"
