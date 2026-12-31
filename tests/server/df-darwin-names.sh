#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/server/df-darwin-names.sh
#
# macOS names volumes and shares with blanks in them. The client writes those as
# "_"; the server must do it for one that sends df's output as it is (#1066).
# Read a column at a time, a blank in the device name moved every figure, and a
# full share was not checked; one in the mount point cut it short.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMOND_CLIENT xymond/xymond_client

work=$(mktempdir)
mkdir -p "$work/home"
: > "$work/analysis.cfg"

run() {	# OS TEST, the sections on stdin: the status, blanks squeezed
	{ echo "@@client|1755640000|127.0.0.1|h.test|$1|$1|"; cat; echo "@@"; } | env \
		XYMONHOME="$work/home" XYMONTMP="$work" \
		"$XYMOND_CLIENT" --local --no-update --config="$work/analysis.cfg" \
		2>"$work/stderr.log" > "$work/out" || fail "xymond_client exited non-zero: $(cat "$work/stderr.log")"
	awk -v s="status h,test.$2 " '{ i = index($0, s) } i { $0 = substr($0, i); f = 1 } f && !i && /status h,test/ { exit } f' "$work/out" | tr -s " "
}

s=$(run darwin disk <<'DF'
[df]
Filesystem     1024-blocks      Used Available Capacity  Mounted on
/dev/disk2s1s1   335032320  12348384 100179308    11%    /
/dev/disk4s1          1000       990        10    99%    /Volumes/My Disk 2
map auto_home            0         0         0   100%    /System/Volumes/Data/home
//me@nas/Share 5      1000       990        10    99%    /Volumes/Share 5
//me@nas/A B C        343G      7.5M      103G     7%    /Volumes/A B C
//me@nas/Dead One - - - 100% /Volumes/Dead One
//me@nas/Joined_Already 1000 990 10 99% /Volumes/Joined_Already
DF
)
assert_contains "/dev/disk2s1s1 335032320 12348384 100179308 11% /
" "$s" "a row without blanks in its names must stay as it is"
assert_contains "/Volumes/My_Disk_2 (99% used) has reached the PANIC level" "$s" "a mount point with blanks was cut short"
assert_contains "map_auto_home 0 0 0 100% /System/Volumes/Data/home" "$s" "a blank in the device name moved the figures"
assert_contains "/Volumes/Share_5 (99% used) has reached the PANIC level" "$s" "a full share whose name ends in a number was not checked"
assert_contains "//me@nas/A_B_C 343G 7.5M 103G 7% /Volumes/A_B_C" "$s" "figures with a unit were not told from the names"
assert_contains "/Volumes/Dead_One is unreachable (not measured)" "$s" "the marker of a mount that does not answer was not read"
assert_contains "/Volumes/Joined_Already (99% used) has reached the PANIC level" "$s" "a name the client has joined must be read as before"

s=$(run darwin inode <<'DF'
[inode]
Filesystem     512-blocks      Used Available Capacity iused      ifree %iused  Mounted on
//me@nas/Share 5     1000       990        10    99%     990         10   99%   /Volumes/Share 5
map auto_home           0         0         0   100%       0          0     -   /System/Volumes/Data/home
DF
)
assert_contains "/Volumes/Share_5 (99% used) has reached the PANIC level" "$s" "an inode row with blanks in its names was not checked"
assert_not_contains "home" "$s" "an automounter map keeps no count of inodes: its row must go"

pass "macOS device names and mount points with blanks are read whole, written with _"
