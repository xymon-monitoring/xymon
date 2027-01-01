#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/client/busybox-linux.sh
#
# xymonclient-linux.sh on a host whose tools are BusyBox's, as OpenWrt's are.
# Its df has -P but neither -l nor -x, and -i on some builds only; its ps takes none of the
# options the client passes; its netstat has no -s; its readlink no -m. The
# client used to send, from such a host, "Disk collection failed" for [df]
# and [inode], an empty [ps], and a usage text in its log at every run.
#
# Pinned here, on the blocks of the script run with stubs that answer as those
# tools do:
#
#   - [df] holds a "df -P" report of the mount points left by the client's own
#     filter: the excluded types and the hard-blocking ones are not named to
#     df, a mount point with a space is one operand, and a filesystem that
#     comes back twice is reported once;
#   - where the mount list holds a hard-blocking type, that df runs behind the
#     sentinel: its rows still arrive, under a header the server reads, and a
#     df that does not answer within the budget is a collection that failed,
#     not a client that waits for it;
#   - with XYMONCLIENT_FS_DF_LOCAL_ONLY=no the hard-blocking mounts are
#     reported as well, named to df without the -x it would refuse;
#   - [inode] is empty where that df has no -i, as on OpenWrt: nothing to
#     check, not a collection that failed;
#   - where it has -i, as on Alpine, [inode] holds its rows under the header
#     BusyBox df -i writes ("Available Capacity"); the server maps those names
#     (#1059), so the client sends what the tool printed, not GNU's spelling;
#   - what df said about the options it refused is not in the client's log;
#   - a df that takes the options is called exactly as before, and once;
#   - a df that fails for another reason is still a collection that failed,
#     and what it said is passed on, "option" in a path's name included;
#   - that df always runs behind the sentinel, a listed type mounted or not;
#   - a df that could not read one mount point still reports the others, and
#     that exception does not reach the remote set;
#   - a df that does not answer is the only one left behind for its report;
#   - a "rootfs" row keeps its name and its columns;
#   - [ps] is BusyBox's own listing, not cut at 132 columns, with the command
#     column headed "CMD" where "COMMAND" started;
#   - [netstat] is empty and says nothing on stderr;
#   - a ps or a netstat that takes the options and fails says so as before.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"
# shellcheck source=tests/client/fs-filter-common.sh
. "$(dirname "$0")/fs-filter-common.sh"

fsf_setup linux XYMONCLIENT_LINUX

blk="$TMP/df-block.sh"
fsf_extract "$blk"
grep -q 'run_df_named' "$blk" \
	|| fail "the [df] block no longer has run_df_named: the fallback this test drives is gone or renamed"

# The kernel's types: proc and overlay are nodev, so excluded by default;
# tmpfs is nodev and kept by XYMONCLIENT_FS_INCLUDE_TYPES; squashfs is named
# in XYMONCLIENT_FS_EXCLUDE_TYPES.
fsf_stub_helper "$blk" fs_filesystems 'printf "nodev proc\nnodev tmpfs\nnodev overlay\n ext4\n squashfs\n nodev nfs\n"'

# use_mounts "TYPE<tab>MOUNTPOINT<tab>DEVICE"... : the mount list the block sees.
use_mounts() {
	: > "$TMP/mounts"
	local m
	for m in "$@"; do printf '%s\n' "$m" >> "$TMP/mounts"; done
	cp "$blk" "$TMP/run.sh"
	fsf_stub_helper "$TMP/run.sh" fs_mounts "cat '$TMP/mounts'"
}

T=$(printf '\t')
base_mounts() {
	use_mounts \
		"ext4${T}/${T}rootfs" \
		"proc${T}/proc${T}proc" \
		"squashfs${T}/rom${T}/dev/root" \
		"tmpfs${T}/tmp${T}tmpfs" \
		"ext4${T}/data${T}/dev/sdb1" \
		"ext4${T}/data/bind${T}/dev/sdb1" \
		"ext4${T}/mnt/usb disk${T}/dev/sdc1" \
		"ext4${T}/mnt/usb  disk${T}/dev/sdc2" \
		"tmpfs${T}/tmp${T}tmpfs" \
		"ext4${T}$TMP/gl*${T}/dev/sdd1" \
		"tmpfs${T}/mnt/under${T}tmpfs" \
		"squashfs${T}/mnt/under${T}/dev/loop0" \
		"squashfs${T}/mnt/over${T}/dev/loop1" \
		"ext4${T}/mnt/over${T}/dev/sde1" \
		"$@"
}
# What the glob in that mount point would become, were it expanded: the block
# runs in $TMP.
: > "$TMP/glob1"; : > "$TMP/glob2"

# A df as BusyBox has it on OpenWrt: -P and operands, nothing else. It answers
# for the device a path is on, so /data/bind comes back as /data. With
# BB_INODES=yes it is Alpine's build, which has -i and heads that report in
# its own words.
cat > "$STUB/df" <<'STUB'
#!/bin/sh
printf '%s\n' "$*" >> "$DF_LOG"
opts=PkmhT; [ "${BB_INODES:-}" = yes ] && opts=PkmhTai
if [ "$1" = --help ]; then
	echo "BusyBox v1.37.0 multi-call binary." >&2
	echo >&2
	echo "Usage: df [-$opts] [-t TYPE] [FILESYSTEM]..." >&2
	exit 0
fi
inodes=no
# The two ways an applet says it, by how BusyBox was built.
refuse() {
	if [ "${BB_WORDING:-}" = invalid ]; then echo "df: invalid option -- '$1'" >&2
	else echo "df: unrecognized option: $1" >&2; fi
	echo "BusyBox v1.37.0 multi-call binary." >&2
	echo >&2
	echo "Usage: df [-$opts] [-t TYPE] [FILESYSTEM]..." >&2
	exit 1
}
for a in "$@"; do
	case $a in
		-i) [ "${BB_INODES:-}" = yes ] || refuse i
		    inodes=yes ;;
		-l|-x) refuse "${a#-}" ;;
	esac
done
[ "$1" = -P ] && shift
[ "$1" = -i ] && shift
# It could not write: what there is stops in the middle of a row.
if [ "${BB_CUT:-}" = yes ]; then
	echo "Filesystem           1024-blocks    Used Available Capacity Mounted on"
	echo "rootfs 1000 400 600 40% /"
	printf '%s' "/dev/other 1000 1"
	echo "df: write error: No space left on device" >&2
	exit 1
fi
if [ "${BB_HEADER_ONLY:-}" = yes ]; then
	echo "Filesystem           1024-blocks    Used Available Capacity Mounted on"
	exit 0
fi
if [ "$inodes" = yes ]; then
	echo "Filesystem              Inodes      Used Available Capacity Mounted on"
	for m in "$@"; do
		case $m in
			/data) echo "/dev/sdb1 0 0 0 0% /data" ;;	# a filesystem that counts no inodes
			*) echo "/dev/other 5000 50 4950 1% $m" ;;
		esac
	done
	exit 0
fi
echo "Filesystem           1024-blocks    Used Available Capacity Mounted on"
for m in "$@"; do
	# A mount point it says nothing of, on stdout at least.
	[ "$m" = "${BB_SILENT_ON:-}" ] && { failed=1; continue; }
	case $m in
		/) echo "rootfs 1000 400 600 40% /" ;;
		/data) echo "/dev/sdb1 1000 500 500 50% /data" ;;
		/data/bind) echo "/dev/sdb1 1000 501 499 51% /data" ;;
		/net/share2) echo "/dev/other 1000 100 900 10% /net/share" ;;
		*) echo "/dev/other 1000 100 900 10% $m" ;;
	esac
	# The remote set, answered for its first mount only, and status 1.
	[ "${BB_REMOTE_FAILS:-}" = yes ] && case $m in /net/*) exit 1 ;; esac
done
# One operand it could not read, under a directory closed to this user: the
# others are answered, and the status says so.
if [ "${BB_UNREADABLE:-}" = yes ]; then
	echo "df: /priv/m: can't find mount point" >&2
	exit 1
fi
exit "${failed:-0}"
STUB
cat > "$STUB/readlink" <<'STUB'
#!/bin/sh
echo "readlink: unrecognized option: m" >&2
exit 1
STUB
chmod +x "$STUB/df" "$STUB/readlink"
export DF_LOG

# run_block [VAR=value...] : run the block; $out is what it printed, $err its
# stderr. Its own status is not part of the contract.
run_block() {
	: > "$DF_LOG"
	mkdir -p "$TMP/probe"
	out=$(cd "$TMP" && env XYMONTMP="$TMP/probe" "$@" $FSF_SHELL "$TMP/run.sh" 2>"$TMP/err") || true
	err=$(cat "$TMP/err")
}
section() {	# $1 = df or inode: that section's lines out of $out
	awk -v want="$1" '
		$0 == "[inode]" { cur = "inode"; next }
		NR == 1 && $0 == "[df]" { cur = "df"; next }
		cur == want' <<<"$out"
}

# ---- the mount points are named, the filter is the client's own -------------
base_mounts
run_block
df=$(section df)
assert_contains "Capacity" "$(sed -n 1p <<<"$df")" \
	"[df] does not start with the header of a df -P report: $df"
assert_contains " /tmp" "$df" "a kept filesystem (tmpfs, in INCLUDE_TYPES) is missing from [df]"
assert_contains "/dev/other 1000 100 900 10% /mnt/usb disk" "$df" \
	"a mount point with a space did not reach df as one operand"
assert_not_contains "/rom" "$df" "a type in XYMONCLIENT_FS_EXCLUDE_TYPES (squashfs) was named to df"
assert_not_contains "/proc" "$df" "a nodev type was named to df"
assert_not_contains "collection failed" "$df" \
	"a df that refuses -l and -x is still reported as a collection that failed"
assert_equal 1 "$(grep -c ' /data$' <<<"$df")" \
	"a mount point df answered for twice, with figures read at two moments, is reported twice"
assert_equal "rootfs 1000 400 600 40% /" "$(grep ' /$' <<<"$df")" \
	"the rootfs row lost its name or its columns"
assert_not_contains "unrecognized option" "$err" \
	"what df said about the options it refused is in the client's log"
named=$(grep -E '^-P /' "$DF_LOG" || true)
assert_contains "/dev/other 1000 100 900 10% /mnt/usb  disk" "$df" \
	"a mount point that differs from another by the blanks in its name was taken for the same one"
assert_equal "-P / /tmp /data /data/bind /mnt/usb disk /mnt/usb  disk $TMP/gl* /mnt/over" "$named" \
	"the df that produced the report was not given the mount points the filter leaves: each once, a glob character as it is, and by the type mounted last where two are stacked"

# What it could write of its answer stops in the middle of a row: not rows to
# send, though its status is the one of a df that could not read a mount point.
run_block BB_CUT=yes
assert_contains "Disk collection failed: df exited 124 with no output" "$(section df)" \
	"an answer cut short in the middle of a row was sent as the report: $(section df)"
assert_contains "no usable answer from the df probe" "$err" \
	"a collection that failed behind the sentinel does not say so in the client's log"
rm -f "$TMP/probe"/df-probe-*

# A mount point df was given and wrote no row for is not in the report, and
# the server cannot tell that from a mount point that is not there: the
# client's log says how many.
run_block BB_SILENT_ON=/data/bind
assert_contains " /tmp" "$(section df)" "the rows df did write were dropped with the one it did not"
assert_contains "df wrote 7 rows for the 8 mount points" "$err" \
	"a mount point left out of the report by df is not said in the client's log: $err"

# The other wording of a refusal, and a usage text after it.
run_block BB_WORDING=invalid
assert_contains "/dev/other 1000 100 900 10% /tmp" "$(section df)" \
	"a df that says \"invalid option\" was not taken for one that refuses -l: $(section df)"
assert_equal "" "$err" "the refusal and usage text of such a df are in the client's log"

# That df printed its header and no row: nothing to send under a header.
run_block BB_HEADER_ONLY=yes
assert_contains "Disk collection failed: df exited 1 with no output" "$(section df)" \
	"a df that answered with its header alone is not reported as a failed collection: $(section df)"

# ---- [inode]: nothing to check without -i -----------------------------------
assert_equal "" "$(section inode)" \
	"[inode] is not empty: a df without -i is a host with no inode data, not a failed collection"

# ---- [inode] from a df that has -i, under the header the server reads -------
run_block BB_INODES=yes
inode=$(section inode)
assert_equal "Filesystem              Inodes      Used Available Capacity Mounted on" "$(sed -n 1p <<<"$inode")" \
	"the header of [inode] is not the one BusyBox df -i printed; the server maps the names (#1059)"
assert_contains "/dev/other 5000 50 4950 1% /tmp" "$inode" \
	"the inode rows of a df that has -i did not arrive"
assert_contains "/dev/other 5000 50 4950 1% /mnt/usb disk" "$inode" \
	"a mount point with a space did not reach df -i as one operand"
assert_not_contains "/rom" "$inode" "an excluded type was named to df -i"
assert_contains "/dev/sdb1 0 0 0 0% /data" "$inode" \
	"a filesystem that counts no inodes is left out by the client: the server does that"
assert_equal "" "$err" \
	"a df -i that answered for every mount point is said to have left some out, or said something else: $err"
assert_equal 1 "$(grep -c 'Mounted on' <<<"$inode")" \
	"df's own inode header was sent beside the one the server reads: $inode"
assert_contains "Capacity" "$(sed -n 1p <<<"$(section df)")" \
	"with a df that has -i, [df] lost its own header"

# ---- a hard-blocking mount in the list: behind the sentinel -----------------
# nfs is a nodev type, so the default exclusions would keep it from df by
# themselves. Named in INCLUDE_TYPES it is no longer excluded, and what keeps
# it from a df that has no -l is the hard-blocking list alone.
NFS_IN='XYMONCLIENT_FS_INCLUDE_TYPES=zfs virtiofs tmpfs nfs'
base_mounts "nfs${T}/net/share${T}server:/export"
run_block "$NFS_IN"
df=$(section df)
assert_contains "Capacity" "$(sed -n 1p <<<"$df")" \
	"with a hard-blocking mount in the list, [df] has no header the server reads: $df"
assert_contains " /tmp" "$df" "with a hard-blocking mount in the list, the local rows did not arrive"
assert_not_contains "/net/share" "$df" "a hard-blocking mount was named to a df that has no -l"
assert_not_contains " /net/share" "$(cat "$DF_LOG")" \
	"a hard-blocking mount was named to df with XYMONCLIENT_FS_DF_LOCAL_ONLY=yes"

# Behind the sentinel as without it, a df that could not read one mount point
# has answered for the others, and those rows are the report.
run_block "$NFS_IN" BB_UNREADABLE=yes
df=$(section df)
assert_not_contains "collection failed" "$df" \
	"one mount point df could not read, with a hard-blocking mount in the list, failed the whole collection"
assert_contains " /tmp" "$df" \
	"the rows of a df that exited non-zero behind the sentinel were dropped"
assert_equal "" "$err" \
	"a df that answered for every mount point it was given is said to have left some out: $err"
base_mounts
run_block BB_UNREADABLE=yes
assert_contains " /tmp" "$(section df)" \
	"the rows of a df that exited non-zero were dropped, with no hard-blocking mount in the list"
base_mounts "nfs${T}/net/share${T}server:/export"

# ---- XYMONCLIENT_FS_DF_LOCAL_ONLY=no: the remote set as well -----------------
# nfs is a nodev type: it is reported once named in INCLUDE_TYPES, as with a
# df that takes the options.
run_block XYMONCLIENT_FS_DF_LOCAL_ONLY=no XYMONCLIENT_FS_INCLUDE_TYPES="zfs virtiofs tmpfs nfs"
df=$(section df)
assert_contains " /tmp" "$df" "with LOCAL_ONLY=no the local rows did not arrive"
assert_contains "/dev/other 1000 100 900 10% /net/share" "$df" \
	"with LOCAL_ONLY=no a hard-blocking mount is not reported by a df that has no -x"
assert_equal 1 "$(grep -c 'Capacity' <<<"$df")" \
	"with LOCAL_ONLY=no [df] does not have exactly one header: $df"
assert_equal "-P /net/share" "$(grep -E '^-P /net' "$DF_LOG" || true)" \
	"the remote set was not named to df on its own, without the exclusions it refuses"
assert_equal "" "$(section inode)" "with LOCAL_ONLY=no [inode] is not empty"
run_block BB_INODES=yes XYMONCLIENT_FS_DF_LOCAL_ONLY=no XYMONCLIENT_FS_INCLUDE_TYPES="zfs virtiofs tmpfs nfs"
inode=$(section inode)
assert_contains "/dev/other 5000 50 4950 1% /net/share" "$inode" \
	"with LOCAL_ONLY=no a hard-blocking mount is missing from the inode report of a df that has -i"
assert_contains "/dev/other 5000 50 4950 1% /tmp" "$inode" \
	"with LOCAL_ONLY=no the local inode rows did not arrive"
rm -f "$TMP/probe"/df-probe-*

# No local filesystem left, and a remote one: its row still goes under a
# header, or the server takes the row for one.
use_mounts "proc${T}/proc${T}proc" "nfs${T}/net/share${T}server:/export"
run_block XYMONCLIENT_FS_DF_LOCAL_ONLY=no "$NFS_IN"
df=$(section df)
assert_contains "Capacity" "$(sed -n 1p <<<"$df")" \
	"with no local filesystem left, the remote rows were sent without a header: $df"
assert_contains "/dev/other 1000 100 900 10% /net/share" "$df" \
	"with no local filesystem left, the remote row did not arrive"
rm -f "$TMP/probe"/df-probe-*
base_mounts "nfs${T}/net/share${T}server:/export"

# Two mounts of one export: such a df answers for the first twice, here too.
base_mounts "nfs${T}/net/share${T}server:/export" "nfs${T}/net/share2${T}server:/export"
run_block XYMONCLIENT_FS_DF_LOCAL_ONLY=no "$NFS_IN"
assert_equal 1 "$(grep -c ' /net/share$' <<<"$(section df)")" \
	"a remote mount point df answered for twice is reported twice: $(section df)"
rm -f "$TMP/probe"/df-probe-*

# The remote set is not the local one: a df that failed there after one row
# left a filesystem out, and a row left out reads as a healthy filesystem.
# Every mount of the set is reported unavailable -- whatever the client's
# environment holds, the name the sentinel's exception once went by included.
run_block XYMONCLIENT_FS_DF_LOCAL_ONLY=no "$NFS_IN" BB_REMOTE_FAILS=yes DFSENTINEL_PARTIAL=yes
df=$(section df)
assert_contains "server:/export - - - 100% /net/share2" "$df" \
	"a remote df that failed after its first row had that row taken for the whole set: $df"
rm -f "$TMP/probe"/df-probe-*
base_mounts "nfs${T}/net/share${T}server:/export"

# The same list, and a df that does not come back: BusyBox df stat()s the
# mounts listed before the one it is given, a dead server's among them. The
# client must not wait for it: had it waited, the row would be in the report.
cp "$STUB/df" "$TMP/df.answering"
BB_PIDS="$TMP/df.pids"; export BB_PIDS
cat > "$STUB/df" <<'STUB'
#!/bin/sh
printf '%s\n' "$*" >> "$DF_LOG"
[ "$1" = --help ] && { echo "Usage: df [-PkmhT] [-t TYPE] [FILESYSTEM]..." >&2; exit 0; }
for a in "$@"; do
	case $a in
		-l|-x|-i) echo "df: unrecognized option: ${a#-}" >&2; exit 1 ;;
	esac
done
echo $$ >> "$BB_PIDS"
exec sleep 30
STUB
chmod +x "$STUB/df"
# end_wedged : the df stubs left sleeping, as the sentinel leaves a real one.
end_wedged() {
	local p
	[ -f "$BB_PIDS" ] || return 0
	while read -r p; do stop_process "$p"; done < "$BB_PIDS"
	: > "$BB_PIDS"
	rm -f "$TMP/probe"/df-probe-*
}
register_cleanup end_wedged
run_block XYMONCLIENT_FS_REMOTE_DF_BUDGET=1 "$NFS_IN"
assert_contains "Disk collection failed: df exited 124 with no output" "$(section df)" \
	"a df that does not answer, with a hard-blocking mount in the list, is not reported as a failed collection: the client waited for it"
end_wedged

# So it is with no mount of a listed type at all: the types are all the client
# knows, and a remote mount of another type is named with the rest.
base_mounts "fuse.sshfs${T}/net/ssh${T}user@host:/dir"
run_block XYMONCLIENT_FS_REMOTE_DF_BUDGET=1
assert_contains "Disk collection failed: df exited 124 with no output" "$(section df)" \
	"a df that does not answer was waited for, where no mount is of a hard-blocking type"
end_wedged
base_mounts "nfs${T}/net/share${T}server:/export"

# With the remote set asked for as well, that df is the only one left behind
# for the report: the remote set is not tried after it.
run_block XYMONCLIENT_FS_REMOTE_DF_BUDGET=1 XYMONCLIENT_FS_DF_LOCAL_ONLY=no "$NFS_IN"
assert_contains "Disk collection failed: df exited 124 with no output" "$(section df)" \
	"with LOCAL_ONLY=no, a df that does not answer for the local set is not a failed collection: $(section df)"
assert_equal "" "$(grep -E '^-P /net' "$DF_LOG" || true)" \
	"after a df that did not answer, a second one was started for the remote set of the same report"
end_wedged
cp "$TMP/df.answering" "$STUB/df"

# ---- a df that takes the options is called as before ------------------------
cat > "$STUB/df" <<'STUB'
#!/bin/sh
printf '%s\n' "$*" >> "$DF_LOG"
echo "Filesystem 1024-blocks Used Available Capacity Mounted on"
echo "/dev/sda1 1000 400 600 40% /"
STUB
base_mounts
run_block
assert_equal 2 "$(grep -c . "$DF_LOG")" \
	"a df that takes -l and -x was not called once for [df] and once for [inode]: $(tr '\n' '|' < "$DF_LOG")"
first=$(sed -n 1p "$DF_LOG")
case " $first " in
	*" -l "*) ;;
	*) fail "a df that takes -l is no longer given it: $first" ;;
esac
case " $first " in
	*" -x squashfs "*) ;;
	*) fail "a df that takes -x is no longer given the excluded types: $first" ;;
esac

# ---- a df that fails with "option" in what it says, but refuses none ---------
# GNU df on a mount whose server is gone: the rows, then a complaint that
# names the path, and status 1. That is not a df without -l: its report is
# sent as it is, once, and what it said goes to the log.
cat > "$STUB/df" <<'STUB'
#!/bin/sh
printf '%s\n' "$*" >> "$DF_LOG"
echo "Filesystem 1024-blocks Used Available Capacity Mounted on"
echo "/dev/sda1 1000 400 600 40% /"
echo "df: /mnt/options-data: Transport endpoint is not connected" >&2
exit 1
STUB
base_mounts
run_block
df=$(section df)
assert_equal 1 "$(grep -c 'Mounted on' <<<"$df")" \
	"a df that failed on a path with \"option\" in its name was taken for one that refuses -l: $df"
assert_equal "" "$(grep -E '^-P /' "$DF_LOG" || true)" \
	"a df that failed on a path with \"option\" in its name was run again by mount point"
assert_contains "/mnt/options-data: Transport endpoint is not connected" "$err" \
	"what a df that takes the options said was not passed on to the client's log"

# ---- 64 is the client's own word for a refusal, not df's ---------------------
cat > "$STUB/df" <<'STUB'
#!/bin/sh
printf '%s\n' "$*" >> "$DF_LOG"
echo "df: something else" >&2
exit 64
STUB
base_mounts
run_block
assert_contains "Disk collection failed: df exited 1 with no output" "$(section df)" \
	"a df that exits 64 without refusing an option was taken for one that does: $(section df)"
assert_equal "" "$(grep -E '^-P /' "$DF_LOG" || true)" \
	"a df that exits 64 without refusing an option was run again by mount point"

# ---- a df that fails for another reason is still a failure -------------------
cat > "$STUB/df" <<'STUB'
#!/bin/sh
echo "df: cannot read table of mounted file systems: Input/output error" >&2
exit 1
STUB
base_mounts
run_block
assert_contains "Disk collection failed: df exited 1 with no output" "$(section df)" \
	"a df that failed without refusing an option is no longer reported as a failed collection"
assert_contains "cannot read table of mounted file systems" "$err" \
	"what a failing df said is no longer passed on to the client's log"

# ---- [ps] and [netstat] ------------------------------------------------------
# Each block with the helper it calls, which the script defines further up.
sed -n '/^opt_refused()/,/^}/p' "$SCRIPT" > "$TMP/helper.sh"
grep -q 'unrecognized option' "$TMP/helper.sh" || fail "opt_refused() was not found in $SCRIPT"
{ cat "$TMP/helper.sh"; sed -n '/^echo "\[netstat\]"/,/^echo "\[ports\]"/p' "$SCRIPT" | sed '$d'; } > "$TMP/net.sh"
{ cat "$TMP/helper.sh"; sed -n '/^echo "\[ps\]"/,/^if command -v dpkg/p' "$SCRIPT" | sed '$d'; } > "$TMP/ps.sh"
grep -q 'netstat -s' "$TMP/net.sh" || fail "the [netstat] block was not found in $SCRIPT"
grep -q 'ps -Aww' "$TMP/ps.sh" || fail "the [ps] block was not found in $SCRIPT"

PS_LOG="$TMP/ps.args"; export PS_LOG
cat > "$STUB/netstat" <<'STUB'
#!/bin/sh
echo "netstat: unrecognized option: s" >&2
echo "Usage: netstat [-ral] [-tuwx] [-en]" >&2
exit 1
STUB
# One "w" stops at 132 columns on OpenWrt's ps; "ww" does not.
cat > "$STUB/ps" <<'STUB'
#!/bin/sh
printf '%s\n' "$*" >> "$PS_LOG"
case " $* " in
	*" -Aww "*|*" -o "*) echo "ps: unrecognized option: A" >&2; exit 1 ;;
esac
echo "  PID USER       VSZ STAT COMMAND"
echo "    1 root      1700 S    /sbin/procd"
case $1 in
	ww) echo "  812 root      1100 S    crond -f -c /etc/crontabs" ;;
	*)  echo "  812 root      1100 S    crond -f" ;;
esac
STUB
chmod +x "$STUB/netstat" "$STUB/ps"

out=$(sh "$TMP/net.sh" 2>"$TMP/err") || true
assert_equal "[netstat]" "$out" "[netstat] is not empty with a netstat that has no -s"
assert_equal "" "$(cat "$TMP/err")" "a netstat that has no -s still writes its usage to the client's log"

: > "$PS_LOG"
out=$(sh "$TMP/ps.sh" 2>"$TMP/err") || true
assert_equal "  PID USER       VSZ STAT CMD" "$(sed -n 2p <<<"$out")" \
	"the ps listing's header does not name the command column CMD, where COMMAND started"
assert_contains "  812 root      1100 S    crond -f -c /etc/crontabs" "$out" \
	"the ps listing's rows were changed, lost, or cut at the width one \"w\" gives"
assert_equal "" "$(cat "$TMP/err")" "a ps that refuses the options still writes that to the client's log"

# Tools that take the options: what they print is the section.
cat > "$STUB/netstat" <<'STUB'
#!/bin/sh
echo "Ip:"
echo "    Forwarding: 2"
STUB
cat > "$STUB/ps" <<'STUB'
#!/bin/sh
echo "    PID    PPID USER      STARTED S PRI %CPU         TIME %MEM        RSZ        VSZ CMD"
echo "      1       0 root     10:00:00 S  19  0.0     00:00:01  0.1       1000       2000 /sbin/init"
STUB
out=$(sh "$TMP/net.sh" 2>"$TMP/err") || true
assert_contains "    Forwarding: 2" "$out" "what a netstat that has -s printed is not in [netstat]"
out=$(sh "$TMP/ps.sh" 2>"$TMP/err") || true
assert_contains "2000 /sbin/init" "$out" "what a ps that takes the options printed is not in [ps]"
assert_not_contains "COMMAND" "$out" "a ps that takes the options had its listing replaced"

# Tools that take the options and fail: what they say is kept, and ps is not
# asked a second time for a listing of another kind.
cat > "$STUB/netstat" <<'STUB'
#!/bin/sh
echo "netstat: cannot open /proc/net/snmp: Permission denied" >&2
exit 1
STUB
cat > "$STUB/ps" <<'STUB'
#!/bin/sh
printf '%s\n' "$*" >> "$PS_LOG"
echo "error: can not access /proc" >&2
exit 1
STUB
out=$(sh "$TMP/net.sh" 2>"$TMP/err") || true
assert_contains "cannot open /proc/net/snmp" "$(cat "$TMP/err")" \
	"what a netstat that has -s said when it failed was dropped"
: > "$PS_LOG"
out=$(sh "$TMP/ps.sh" 2>"$TMP/err") || true
assert_contains "can not access /proc" "$(cat "$TMP/err")" \
	"what a ps that takes the options said when it failed was dropped"
assert_equal 1 "$(grep -c . "$PS_LOG")" \
	"a ps that takes the options and failed was asked again, for BusyBox's listing"

pass "xymonclient-linux.sh reports from BusyBox tools: df by mount point, ps and netstat as they have them"
