#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/server/inode-sunos-raw-df.sh
#
# The Solaris client no longer reshapes its inode report: it sends df -i as it
# prints (see #1066). Solaris `df -o i` and `/usr/ucb/df -i` both name their
# columns "Filesystem iused ifree %iused Mounted on", which is exactly what the
# solaris handler reads by name -- so no client reshaping is needed. This pins
# that the server reads those columns and re-emits canonical, with itotal =
# iused + ifree.
#
# The column layout is confirmed against a real Solaris 11.4 df -o i capture.
# Inode accounting is UFS-only and the CI Solaris host is ZFS, so the dialect
# observatory's Solaris lane builds a UFS filesystem on a lofi device and
# captures its df -o i: it prints exactly "Filesystem iused ifree %iused
# Mounted on", with the device in column 0. Non-UFS types emit "operation not
# applicable" on stderr, which the client discards with "2>/dev/null". The row
# values below are illustrative.
#
# Driven through the real xymond_client in --local --no-update mode.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMOND_CLIENT xymond/xymond_client

work=$(mktempdir)
mkdir -p "$work/home"
: > "$work/analysis.cfg"

out=$(printf '%s' "@@client|1755640000|127.0.0.1|sol.test|sunos|sunos|
[inode]
Filesystem             iused   ifree %iused Mounted on
/dev/dsk/c16t6d0s0     199587 1664093    11% /
/dev/dsk/c3t0d0s3       75306  897302     8% /var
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
	"the raw Solaris df -o i was not re-emitted in the canonical inode layout"
assert_contains "/dev/dsk/c16t6d0s0 1863680 199587 1664093 11% /" "$out" \
	"Solaris iused/ifree/%iused were not read by name (iused+ifree=1863680, %iused=11%)"
assert_contains "/dev/dsk/c3t0d0s3 972608 75306 897302 8% /var" "$out" \
	"the second row was misread"

pass "xymond reads Solaris df -o i inode columns by name and re-emits canonical"
