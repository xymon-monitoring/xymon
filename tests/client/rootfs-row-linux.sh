#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/client/rootfs-row-linux.sh
#
# xymonclient-linux.sh renames a df row whose device is "rootfs" after what
# /dev/root links to: on the kernels the rule was written for, df named the
# root filesystem "rootfs" and /dev/root was a link to its device.
#
# Where /dev/root does not exist, "readlink -m" does not fail: it answers with
# the path it was given. The row was then renamed "/dev/root", a device the
# host does not have, and three characters longer than the name it replaced,
# so the row no longer lined up with the others:
#
#     none               8075868       184   8075684       1% /mnt/wslg
#     /dev/root             8070748      3412   8067336       1% /init
#     none               8075868       168   8075700       1% /run/shm
#
# That is a WSL2 Ubuntu 22.04 client, where the row is not the root filesystem
# either: it is the initramfs, mounted on /init.
#
# Pinned here, on the [df] and [inode] blocks run with a df that prints such a
# row and a readlink that answers as GNU's does:
#
#   - no link at /dev/root: the row keeps the name and the columns df gave it;
#   - a link at /dev/root: the row takes the name of the device it leads to.
#
# A readlink without -m is tests/client/busybox-linux.sh's.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"
# shellcheck source=tests/client/fs-filter-common.sh
. "$(dirname "$0")/fs-filter-common.sh"

fsf_setup linux XYMONCLIENT_LINUX

blk="$TMP/df-block.sh"
fsf_extract "$blk"
grep -q 'readlink -m /dev/root' "$blk" \
	|| fail "the [df] block no longer asks readlink for /dev/root: the rule this test drives is gone or reworded"

T=$(printf '\t')
fsf_stub_helper "$blk" fs_filesystems 'printf "nodev rootfs\nnodev tmpfs\nnodev proc\n ext4\n"'
fsf_stub_helper "$blk" fs_mounts "printf '%s\n' 'ext4${T}/${T}/dev/sdd' 'rootfs${T}/init${T}rootfs' 'tmpfs${T}/mnt/wslg${T}none'"

# df as GNU's prints it, whatever it is asked: the row under test between two
# others, so a row that moved shows against its neighbours.
cat > "$STUB/df" <<'STUB'
#!/bin/sh
printf '%s\n' "$*" >> "$DF_LOG"
inodes=no
for a in "$@"; do [ "$a" = -i ] && inodes=yes; done
if [ "$inodes" = yes ]; then
	echo "Filesystem       Inodes   IUsed    IFree IUse% Mounted on"
	echo "none            2018967      23  2018944    1% /mnt/wslg"
	echo "rootfs          2017687      12  2017675    1% /init"
	echo "/dev/sdd       16777216 3269084 13508132   20% /"
	exit 0
fi
echo "Filesystem     1024-blocks      Used Available Capacity Mounted on"
echo "none               8075868       184   8075684       1% /mnt/wslg"
echo "rootfs             8070748      3412   8067336       1% /init"
echo "/dev/sdd         263112772 192911072  56763544      78% /"
STUB
# readlink -m as GNU's answers: the path itself where nothing is there to
# follow, what the link leads to where there is one.
cat > "$STUB/readlink" <<'STUB'
#!/bin/sh
[ "$1" = -m ] || { echo "readlink stub: expected -m, got: $*" >&2; exit 2; }
if [ -n "${ROOT_LINK:-}" ]; then echo "$ROOT_LINK"; else echo "$2"; fi
STUB
chmod +x "$STUB/df" "$STUB/readlink"
export DF_LOG

run_block() {
	: > "$DF_LOG"
	mkdir -p "$TMP/probe"
	out=$(cd "$TMP" && env XYMONTMP="$TMP/probe" "$@" $FSF_SHELL "$blk" 2>"$TMP/err") || true
}
row() {	# $1 = df or inode: the /init row of that section
	awk -v want="$1" '
		$0 == "[inode]" { cur = "inode"; next }
		NR == 1 && $0 == "[df]" { cur = "df"; next }
		cur == want && / \/init$/' <<<"$out"
}

# ---- no link at /dev/root ----------------------------------------------------
run_block
[ -s "$DF_LOG" ] || { cat "$TMP/err" >&2; fail "the block did not call df"; }
assert_equal "rootfs             8070748      3412   8067336       1% /init" "$(row df)" \
	"with nothing at /dev/root the rootfs row of [df] did not keep the name and the columns df gave it"
assert_equal "rootfs          2017687      12  2017675    1% /init" "$(row inode)" \
	"with nothing at /dev/root the rootfs row of [inode] did not keep the name and the columns df gave it"

# ---- /dev/root is a link to the device ---------------------------------------
run_block ROOT_LINK=/dev/mmcblk0p2
assert_equal "/dev/mmcblk0p2             8070748      3412   8067336       1% /init" "$(row df)" \
	"with a link at /dev/root the rootfs row of [df] did not take the name of the device it leads to"
assert_equal "/dev/mmcblk0p2          2017687      12  2017675    1% /init" "$(row inode)" \
	"with a link at /dev/root the rootfs row of [inode] did not take the name of the device it leads to"

pass "a rootfs row keeps its name unless /dev/root leads to a device"
