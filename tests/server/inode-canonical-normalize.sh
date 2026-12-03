#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/server/inode-canonical-normalize.sh
#
# The inode RRD is the shared, positional do_disk.c: it reads used from
# column 2, the percentage from column 4 and the mount from column 5. For
# that to hold, the inode report reaching it must be in one fixed column
# order whatever the client's df -i printed.
#
# unix_inode_report() already reads the free, used, capacity and mount
# columns by name, so it can take df -i in any order. This pins that it then
# re-emits each row in the canonical order the RRD reads by position --
# Filesystem itotal iused ifree %iused Mounted on -- with itotal computed as
# iused + ifree, so a client may send df -i raw and the server normalises it.
#
# Driven through the real xymond_client in --local --no-update mode, where
# statuses print to stdout instead of being sent.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMOND_CLIENT xymond/xymond_client

work=$(mktempdir)
mkdir -p "$work/home"
: > "$work/analysis.cfg"

# A freebsd [inode] section whose measured columns are deliberately NOT in
# canonical order: capacity before used before free. unix_inode_report reads
# them by name (ifree/iused/%iused/Mounted). /remote is the unavailable-mount
# marker: iused and ifree are "-", so itotal cannot be summed and stays "-".
out=$(printf '%s' "@@client|1755640000|127.0.0.1|raw.test|freebsd|freebsd|
[inode]
Filesystem %iused iused ifree Mounted on
/dev/ld0a 15% 41020 218050 /
srv:/exp 100% - - /remote
@@
" | env \
	XYMONHOME="$work/home" \
	XYMONTMP="$work" \
	"$XYMOND_CLIENT" --local --no-update --config="$work/analysis.cfg" \
	2>"$work/stderr.log") || fail "xymond_client exited non-zero: $(cat "$work/stderr.log")"

# The report is a table: each column as wide as its widest value, the names
# to the left and the figures to the right, as df prints one. The rows used to
# be written with one blank between two values, which is the same report to
# the RRD handler, and columns nobody can read down on the status page.
table=$(grep -E '^(Filesystem|/dev/ld0a|srv:/exp) ' <<<"$out")
want='Filesystem itotal iused  ifree %iused Mounted on
/dev/ld0a  259070 41020 218050    15% /
srv:/exp        -     -      -   100% /remote'
assert_equal "$want" "$table" \
	"the re-emitted inode report is not padded into a table"

# The order and the values, whatever the padding.
out=$(tr -s ' ' <<<"$out")

assert_contains "Filesystem itotal iused ifree %iused Mounted on" "$out" \
	"the re-emitted inode report does not carry the canonical header the RRD reads by position"
assert_contains "/dev/ld0a 259070 41020 218050 15% /" "$out" \
	"the scrambled row was not re-emitted canonical with itotal = iused + ifree"
assert_contains "srv:/exp - - - 100% /remote" "$out" \
	"the unavailable-mount marker lost its itotal = \"-\" or was reordered"

pass "xymond re-emits a df -i report in canonical column order whatever order the client sent"
