#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/server/inode-freebsd-raw-df.sh
#
# The FreeBSD client no longer reshapes df -i: it sends the table as df prints
# it and the server reshapes to the canonical inode layout (see #1066). FreeBSD
# df -i prints the disk columns and the inode columns in one table:
#
#   Filesystem 1K-blocks Used Avail Capacity iused ifree %iused Mounted on
#
# so the used/free/capacity columns the server wants are not where they sit in
# a reshaped report, and four disk-side columns precede them. unix_inode_report()
# reads them by name, so the extra columns must not fool it: iused/ifree/%iused
# are taken by name, the device stays column 0, and itotal is iused + ifree --
# not, say, the Used or Capacity disk column.
#
# Driven through the real xymond_client in --local --no-update mode.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMOND_CLIENT xymond/xymond_client

work=$(mktempdir)
mkdir -p "$work/home"
: > "$work/analysis.cfg"

# A raw FreeBSD `df -i` body, as the client now sends it (its "-" no-inode-limit
# rows already dropped client-side). Disk columns 2-5 carry values that would be
# wrong if read as inode counts: Used=50000000 and Capacity=50% must not appear
# as iused or %iused.
out=$(printf '%s' "@@client|1755640000|127.0.0.1|fbsd.test|freebsd|freebsd|
[inode]
Filesystem  1K-blocks     Used    Avail Capacity iused  ifree %iused Mounted on
/dev/ada0p2 100000000 50000000 50000000     50%  41020 218050    16% /
/dev/ada0p3  20000000  1000000 19000000      5%   1024  65512     2% /var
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
	"the raw FreeBSD df -i was not re-emitted in the canonical inode layout"
assert_contains "/dev/ada0p2 259070 41020 218050 16% /" "$out" \
	"the inode columns were not read by name past FreeBSD's four disk columns (iused+ifree=259070, %iused=16%)"
assert_contains "/dev/ada0p3 66536 1024 65512 2% /var" "$out" \
	"the second row was misread -- a disk column (Used/Capacity) leaked into the inode fields"

pass "xymond reads FreeBSD's raw df -i inode columns by name past its disk columns and re-emits canonical"
