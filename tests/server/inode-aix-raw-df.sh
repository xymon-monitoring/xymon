#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/server/inode-aix-raw-df.sh
#
# The AIX client no longer reshapes its inode report, and no longer uses the
# System V df: it sends "df -v" as it prints (see #1066). df -v is tabular with
# the disk columns before the inode ones:
#
#   Filesystem 512-blocks Used Free %Used Iused Ifree %Iused Mounted on
#
# The aix handler reads iused/ifree/%iused/Mounted by name; AIX capitalises them
# (Iused/Ifree/%Iused), which selectcolumn() matches case-insensitively. This
# pins that the server reads the inode columns past the four disk ones, is not
# fooled by the disk "Free" (vs "Ifree") or "%Used" (vs "%Iused"), and re-emits
# canonical with itotal = Iused + Ifree.
#
# The df -v layout is from the IBM AIX df command reference, not a capture: AIX
# runs on POWER and is not emulable in CI, so its samples are added out of band.
# Real df -v output still needs verifying on an AIX host.
#
# Driven through the real xymond_client in --local --no-update mode.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMOND_CLIENT xymond/xymond_client

work=$(mktempdir)
mkdir -p "$work/home"
: > "$work/analysis.cfg"

# Disk %Used=65%, inode %Iused=7%: distinct, so a handler that read the disk
# column would show 65% here. Disk Free=2104184, inode Ifree=245754: likewise.
out=$(printf '%s' "@@client|1755640000|127.0.0.1|aix.test|aix|aix|
[inode]
Filesystem    512-blocks      Used      Free %Used    Iused    Ifree %Iused Mounted on
/dev/hd4         5898240   3794056   2104184   65%    16390   245754     7% /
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
	"the raw AIX df -v was not re-emitted in the canonical inode layout"
assert_contains "/dev/hd4 262144 16390 245754 7% /" "$out" \
	"AIX Iused/Ifree/%Iused were not read by name past the disk columns (Iused+Ifree=262144, %Iused=7% not the disk 65%)"

pass "xymond reads AIX df -v inode columns by name, past the disk columns and the %Used/%Iused and Free/Ifree near-misses"
