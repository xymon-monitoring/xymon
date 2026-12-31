#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/server/df-wrapped-rows.sh
#
# df prints a device name too long for its column on a line of its own, the
# figures on the next. The AIX and HP-UX clients join the two; the server must
# read them as df prints them (#1066). It did for Linux only: elsewhere a full filesystem on such a row was not checked, and the
# status was green. tests/server/df-plain-linux.sh has what is not to be joined.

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

long=/dev/a-device-name-that-is-too-long-for-its-column

while IFS='|' read -r os disk inode; do
	s=$(printf '[df]\n%s\n%s\n      1000   990   10   99%%   /data\n' "$disk" "$long" | run "$os" disk)
	assert_match "^status h,test\.disk red " "$s" "$os: a full filesystem on a wrapped row was not checked"
	assert_contains "$long 1000 990 10 99% /data" "$s" "$os: a wrapped row is not shown on one line"
	s=$(printf '[inode]\n%s\n%s\n      1000   990   10   99%%   990   10   99%%   /data\n' "$inode" "$long" | run "$os" inode)
	assert_match "^status h,test\.inode red " "$s" "$os: a filesystem out of inodes on a wrapped row was not checked"
	assert_contains "$long 1000 990 10 99% /data" "$s" "$os: a wrapped inode row is not shown on one line"
done <<'LIST'
aix|Filesystem 1024-blocks Used Free %Used Mounted on|Filesystem 512-blocks Used Free %Used Iused Ifree %Iused Mounted on
hp-ux|Filesystem 1024-blocks Used Available Capacity Mounted on|Filesystem kbytes used avail %used iused ifree %iuse Mounted on
LIST

pass "a df row wrapped onto two lines is read from AIX and HP-UX"
