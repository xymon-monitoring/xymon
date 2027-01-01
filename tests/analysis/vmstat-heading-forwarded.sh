#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/analysis/vmstat-heading-forwarded.sh
#
# The client sends vmstat's whole output in [vmstat], headings included;
# xymond_client forwards its last row to xymond_rrd as "data HOST.vmstat".
# It now forwards vmstat's column headings too (#546), on the line after the
# row: an older xymond_rrd reads the line after the OS name and stops at its
# end, so the heading has to come after it. tests/rrd/vmstat-by-heading.sh is
# the reading side.
#
# Pinned here, through the real xymond_client in --local --no-update mode:
#   - the data message is the OS name, the last row, then the heading line
#   - the heading is the line of column names: the last line above the row
#     that does not start with a number, under the group line (and, on AIX,
#     under a row of dashes)

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMOND_CLIENT xymond/xymond_client

work=$(mktempdir)
mkdir -p "$work/home"
: > "$work/analysis.cfg"

data_message() {	# HOST OS, then the [vmstat] body on stdin
	{ echo "@@client|1755640000|127.0.0.1|$1.test|$2|$2|"; echo '[vmstat]'; cat; echo '@@'; } | env \
		XYMONHOME="$work/home" \
		XYMONTMP="$work" \
		"$XYMOND_CLIENT" --local --no-update --config="$work/analysis.cfg" \
		2>"$work/stderr.log" | sed -n "/^data $1,test\\.vmstat\$/,+3p" \
		|| fail "xymond_client exited non-zero: $(cat "$work/stderr.log")"
}

out=$(data_message lx linux <<'EOF'
procs -----------memory---------- ---swap-- -----io---- -system-- -------cpu-------
 r  b   swpd   free   buff  cache   si   so    bi    bo   in   cs us sy id wa st gu
 0  0      0 14418904  44048 1232500    0    0 22988 36416 8800   25 12  9 73  6  0  0
 0  0      0 14421588  44048 1232532    0    0     0 23520  672  610  0  0 98  2  0  0
EOF
)
want='data lx,test.vmstat
linux
 0  0      0 14421588  44048 1232532    0    0     0 23520  672  610  0  0 98  2  0  0
 r  b   swpd   free   buff  cache   si   so    bi    bo   in   cs us sy id wa st gu'
assert_equal "$want" "$out" \
	"the vmstat data message must be the OS, the last row, then the column headings"

out=$(data_message ax aix <<'EOF'

System configuration: lcpu=4 mem=8192MB

kthr    memory              page              faults        cpu
----- ----------- ------------------------ ------------ -----------
 r  b   avm   fre  re  pi  po  fr   sr  cy  in   sy  cs us sy id wa
 1  1 1006403  15318   0   0   0   0    0   0  20   597  396  0  0 99  0
EOF
)
want='data ax,test.vmstat
aix
 1  1 1006403  15318   0   0   0   0    0   0  20   597  396  0  0 99  0
 r  b   avm   fre  re  pi  po  fr   sr  cy  in   sy  cs us sy id wa'
assert_equal "$want" "$out" \
	"the heading is the line of column names, under the group line and AIX's row of dashes"

pass "xymond_client forwards vmstat's column headings after the data row"
