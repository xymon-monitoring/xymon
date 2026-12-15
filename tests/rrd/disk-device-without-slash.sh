#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/rrd/disk-device-without-slash.sh
#
# do_disk_rrd() picks its column layout by sniffing the message text. A report
# whose header says "Filesystem" starts as the Windows layout, where the disk
# is named by the first column (a drive letter), and becomes the Unix layout,
# where it is named by the mount point in the sixth, at the first row that
# proves it.
#
# The proof used to be a slash in the first column, the device. A df row whose
# device has none was therefore read as a Windows row for as long as it came
# before any /dev/... row:
#
#     Filesystem     1024-blocks      Used Available Capacity Mounted on
#     none               8075868         4   8075864       1% /mnt/wsl
#     /dev/sdd         263112772 192916880  56757736      78% /
#
# and /mnt/wsl was trended as "disk,none.rrd". "none", "tmpfs", "rootfs" and a
# ZFS pool are all such devices. Which row comes first is not the client's to
# keep stable either: on WSL2 the listing opens with a /dev/sdb row that the
# shipped analysis.cfg ignores, so the status the handler reads opens with the
# "none" row above -- measured on a WSL2 Ubuntu 22.04 client, where the
# /mnt/wsl graph went NaN while a "none" graph filled.
#
# Both halves are asserted: the Unix report, and a drive-letter report that
# must keep naming the disk from its first column, because the same line of
# code decides both.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMOND_RRD "xymond/xymond_rrd"

work=$(mktempdir)
ts=$(date +%s)
mkdir -p "$work/tmp" "$work/rrd" "$work/home/etc"
: > "$work/home/etc/analysis.cfg"
: > "$work/hosts.cfg"

status_head() {
	# $1 = hostname, $2 = column
	printf '@@status|%s|127.0.0.1|origin|%s|%s|%s|green||green|%s|0||0||%s|0|linux|/\n' \
		"$ts" "$1" "$2" "$((ts+1800))" "$ts" "$ts"
}

{
	status_head wslhost disk
	printf 'green disk report - Filesystems ok\n'
	printf 'Filesystem     1024-blocks      Used Available Capacity Mounted on\n'
	printf 'none               8075868         4   8075864       1%% /mnt/wsl\n'
	printf '/dev/sdd         263112772 192916880  56757736      78%% /\n'
	printf 'none               8075868       184   8075684       1%% /mnt/wslg\n'
	printf '@@\n'

	# No /dev/... row at all: nothing after the first row can rescue it.
	status_head poolhost disk
	printf 'green disk report - Filesystems ok\n'
	printf 'Filesystem     1024-blocks      Used Available Capacity Mounted on\n'
	printf 'tank               8075868         4   8075864       1%% /export/data\n'
	printf 'tmpfs              8075868       184   8075684       1%% /dev/shm\n'
	printf '@@\n'

	# The inode report goes through the same handler.
	status_head wslhost inode
	printf 'green inode report - Filesystems ok\n'
	printf 'Filesystem      Inodes  IUsed   IFree IUse%% Mounted on\n'
	printf 'none           2018967      2 2018965    1%% /mnt/wsl\n'
	printf '/dev/sdd      16777216 912345 15864871   6%% /\n'
	printf '@@\n'

	# A drive-letter report keeps the layout it has always had.
	status_head winhost disk
	printf 'green disk report - Filesystems ok\n'
	printf 'Filesystem   1K-blocks     Used    Avail Capacity  Mounted\n'
	printf 'C              8056408  5637468  2418940    70%%    /FIXED/C\n'
	printf 'D:             4028204  1007051  3021153    25%%    /FIXED/D\n'
	printf '@@\n'
} | env XYMONHOME="$work/home" XYMONTMP="$work/tmp" XYMONRUNDIR="$work/tmp" \
	HOSTSCFG="$work/hosts.cfg" \
	"$XYMOND_RRD" --rrddir="$work/rrd" >"$work/worker.log" 2>&1 \
	|| { cat "$work/worker.log" >&2; fail "the worker exited non-zero"; }

files_of() {
	# The RRD files of one host, sorted, on one line.
	[ -d "$work/rrd/$1" ] || { cat "$work/worker.log" >&2; fail "no RRD directory was created for $1"; }
	( cd "$work/rrd/$1" && LC_ALL=C ls | LC_ALL=C sort | tr '\n' ' ' | sed 's/ $//' )
}

assert_equal "disk,mnt,wsl.rrd disk,mnt,wslg.rrd disk,root.rrd inode,mnt,wsl.rrd inode,root.rrd" \
	"$(files_of wslhost)" \
	"a row whose device has no slash was not named by its mount point when it came before a /dev row"

assert_equal "disk,dev,shm.rrd disk,export,data.rrd" \
	"$(files_of poolhost)" \
	"a report with no /dev row at all was not named by its mount points"

assert_equal "disk,C.rrd disk,D:.rrd" \
	"$(files_of winhost)" \
	"a drive-letter report was not named by its first column"

pass "a df row is named by its mount point whether or not its device has a slash"
