#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/server/inode-uncounted-rows.sh
#
# df -i has a row for filesystems that keep no count of inodes: "-" for the
# part used, or none used. The clients leave those rows out; the server must do it for one that
# sends df -i as it prints (#1066). The rows are from FreeBSD 15.2 and NetBSD
# 10.2. The marker of a mount that does not answer, "-" and 100%, stays, and
# so does a filesystem with no inodes left.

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

s=$(run freebsd inode <<'DF'
[inode]
Filesystem        1K-blocks    Used     Avail Capacity iused    ifree %iused  Mounted on
/dev/gpt/rootfs   208194984 3133964 188405424     2%   49705 26916309    0%   /
devfs                     1       0         1     0%       0        0     -   /dev
/dev/gpt/efiboot0     32764     652     32111     2%       0        0     -   /boot/efi
share                  1000       1       999     1%    -207      207     -   /bogus
/dev/ada2p1            1000       1       999     1%     500        0  100%   /noneleft
nas:/export - - - 100% - - 100% /dead
DF
)
assert_not_contains "/bogus" "$s" "a row with - for the part used must go, whatever its counts"
assert_contains "/noneleft (100% used) has reached the PANIC level" "$s" "a filesystem with no inodes left must be red"
assert_contains "/dead is unreachable (not measured)" "$s" "the marker of a mount that does not answer must stay"
assert_not_contains " /dev
" "$s" "devfs keeps no count of inodes: its row must go"
assert_not_contains "/boot/efi" "$s" "msdosfs keeps no count of inodes: its row must go"

s=$(run netbsd inode <<'DF'
[inode]
Filesystem     512-blocks         Used        Avail %Cap      iUsed     iAvail %iCap Mounted on
/dev/dk0        400550448      2547000    377975928   0%      34634   12486324    0% /
kernfs                  2            2            0 100%          0          0    0% /kern
DF
)
assert_contains "/dev/dk0 12520958 34634 12486324 0% /" "$s" "the root filesystem must stay"
assert_not_contains "/kern" "$s" "kernfs keeps no count of inodes: its row must go"

s=$(run aix inode <<'DF'
[inode]
Filesystem    512-blocks      Used      Free %Used    Iused    Ifree %Iused Mounted on
/dev/hd4          524288    400000    124288   77%    12000    15000    45% /
/proc                  -         -         -    -         -        -     -  /proc
DF
)
assert_contains "/dev/hd4 27000 12000 15000 45% /" "$s" "the root filesystem must stay"
assert_not_contains "/proc" "$s" "AIX's /proc keeps no count of inodes: its row must go"

s=$(run aix inode <<'DF'
[inode]
Filesystem    512-blocks      Used      Free %Used    Iused    Ifree %Iused Mounted on
/proc                  -         -         -    -         -        -     -  /proc
DF
)
assert_match "^status h,test\.inode clear " "$s" "with no filesystem that counts inodes there is nothing to check: clear, as for an empty report"
assert_contains "No filesystems reporting inode data" "$s" "the status must say that nothing was checked"

pass "the inode status leaves out filesystems that keep no count of inodes, and nothing else"
