#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/server/inode-hpux-raw-bdf.sh
#
# The HP-UX client no longer reconstructs the SysV "df -il" multi-line format:
# it sends the Berkeley df's tabular inode report, "bdf -il" (see #1066):
#
#   Filesystem kbytes used avail %used iused ifree %iuse Mounted on
#
# so four disk columns precede the inode ones, and HP-UX spells the inode
# capacity "%iuse" -- one letter off the disk "%used" and the handler's older
# "%iused". The handler asks for all three ("%iused|iused%|%iuse"). This pins
# that the server reads iused/ifree/%iuse by name past the disk columns, is not
# fooled by "%used", and re-emits canonical with itotal = iused + ifree; it
# fails if the handler does not know "%iuse".
#
# The layout is from the HP-UX bdf(1M) man page and 11i handbook, not a capture:
# HP-UX runs on PA-RISC/Itanium and is not emulable in CI, so its samples are
# added out of band. Real bdf -il output still needs verifying on an HP-UX host.
#
# Driven through the real xymond_client in --local --no-update mode.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMOND_CLIENT xymond/xymond_client

work=$(mktempdir)
mkdir -p "$work/home"
: > "$work/analysis.cfg"

# Disk capacity %used=87%, inode %iuse=97%: distinct, so a handler that read the
# disk column would show 87% here.
out=$(printf '%s' "@@client|1755640000|127.0.0.1|hpux.test|hpux|hpux|
[inode]
Filesystem          kbytes    used   avail %used iused ifree %iuse Mounted on
/dev/vg00/lvol5    8388608 7302912 1077272   87% 994077 33923   97% /sapmnt/LDS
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
	"the raw HP-UX bdf -il was not re-emitted in the canonical inode layout"
assert_contains "/dev/vg00/lvol5 1028000 994077 33923 97% /sapmnt/LDS" "$out" \
	"HP-UX iused/ifree/%iuse were not read by name past the disk columns (iused+ifree=1028000, %iuse=97% not the disk 87%)"

pass "xymond reads HP-UX bdf -il inode columns by name, past the disk columns and the %used/%iuse near-miss"
