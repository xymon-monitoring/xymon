#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/client/rootfs-row-linux.sh
#
# df can name a device "rootfs": the root filesystem on some kernels, the
# initramfs on /init on WSL2. The client wrote the name of what /dev/root links
# to in its place. It sends the row as df printed it (#1066): the server goes by
# the mount point.
#
# Run on the [df] and [inode] blocks, with a df that prints such a row and a
# readlink that would lead to a device.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"
# shellcheck source=tests/client/fs-filter-common.sh
. "$(dirname "$0")/fs-filter-common.sh"

fsf_setup linux XYMONCLIENT_LINUX

blk="$TMP/df-block.sh"
fsf_extract "$blk"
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
cat > "$STUB/readlink" <<'STUB'
#!/bin/sh
echo /dev/mmcblk0p2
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

run_block
[ -s "$DF_LOG" ] || { cat "$TMP/err" >&2; fail "the block did not call df"; }
assert_equal "rootfs             8070748      3412   8067336       1% /init" "$(row df)" \
	"the rootfs row of [df] is not as df printed it"
assert_equal "rootfs          2017687      12  2017675    1% /init" "$(row inode)" \
	"the rootfs row of [inode] is not as df printed it"

pass "a rootfs row is sent as df prints it"
