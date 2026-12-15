#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/server/disk-report-aligned.sh
#
# The disk status ends with the client's df report. It was passed on as it
# came, padded as each client pads it: df with widths of its own, the macOS
# client two blanks apart, and the Linux client with a row that no longer
# lines up once it has renamed "rootfs" to a longer name --
#
#     none               8075868       184   8075684       1% /mnt/wslg
#     /dev/root             8070748      3412   8067336       1% /init
#
# unix_disk_report() now pads the report itself: each column as wide as its
# widest value, the names to the left and the figures to the right. Nothing
# but blanks changes. Pinned here, through the real xymond_client in --local
# --no-update mode, where statuses print to stdout:
#
#   - a row shifted by the client lines up again;
#   - the header's words, the column order and every value are the client's;
#   - a mount point with a blank in it is kept whole, as the last column;
#   - a row with nothing measured ("-") lines up as figures do;
#   - a report two blanks apart comes out one blank apart;
#   - a report with more columns than df -P has keeps them all;
#   - what is not a report -- a collection that failed -- is passed on as is.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMOND_CLIENT xymond/xymond_client

work=$(mktempdir)
mkdir -p "$work/home"
: > "$work/analysis.cfg"

# report HOST OS SECTION-BODY : the lines of that host's disk status that
# belong to the df report, as the server wrote them.
report() {
	local out
	out=$(printf '@@client|1755640000|127.0.0.1|%s|%s|%s|\n[df]\n%s\n@@\n' "$1" "$2" "$2" "$3" | env \
		XYMONHOME="$work/home" \
		XYMONTMP="$work" \
		"$XYMOND_CLIENT" --local --no-update --config="$work/analysis.cfg" \
		2>"$work/stderr.log") || fail "xymond_client exited non-zero: $(cat "$work/stderr.log")"
	# From the disk status to the next one, less the status line itself, the
	# verdict lines and the blank lines around them.
	awk '
		/^[ \t]*status [^ ]*\.disk / { on = 1; next }
		/^[ \t]*status / { on = 0 }
		on && !/^&/ && !/^$/' <<<"$out"
}

# ---- a Linux report, one row shifted by the client ---------------------------
got=$(report wsl.test linux 'Filesystem     1024-blocks      Used Available Capacity Mounted on
none               8075868         4   8075864       1% /mnt/wsl
/dev/sdd         263112772 192919100  56755516      78% /
/dev/root             8070748      3412   8067336       1% /init
/dev/sdc1           1000000    500000    500000      50% /mnt/usb disk
srv:/exp                  -         -         -     100% /remote')
want='Filesystem 1024-blocks      Used Available Capacity Mounted on
none           8075868         4   8075864       1% /mnt/wsl
/dev/sdd     263112772 192919100  56755516      78% /
/dev/root      8070748      3412   8067336       1% /init
/dev/sdc1      1000000    500000    500000      50% /mnt/usb disk
srv:/exp             -         -         -     100% /remote'
assert_equal "$want" "$got" \
	"the df report of a disk status is not padded into a table, or lost a word, a value or a mount point with a blank"

# ---- two blanks apart, sizes with a unit --------------------------------------
got=$(report mac.test darwin 'Filesystem    Size  Used  Avail  Capacity  Mounted on
/dev/disk3s5  995G  520G  448G   54%       /System/Volumes/Data')
want='Filesystem   Size Used Avail Capacity Mounted on
/dev/disk3s5 995G 520G  448G      54% /System/Volumes/Data'
assert_equal "$want" "$got" \
	"a report whose columns are two blanks apart was not written one blank apart, with its own words"

# ---- more columns than df -P has ----------------------------------------------
got=$(report bsd.test freebsd 'Filesystem  1K-blocks    Used   Avail Capacity iused ifree %iused  Mounted on
/dev/ada0p2  20307196 5621492 13061132    30%  41020 218050   16%   /
zroot/var 1000 10 990 1% - - - /var')
want='Filesystem  1K-blocks    Used    Avail Capacity iused  ifree %iused Mounted on
/dev/ada0p2  20307196 5621492 13061132      30% 41020 218050    16% /
zroot/var        1000      10      990       1%     -      -      - /var'
assert_equal "$want" "$got" \
	"a report with inode columns beside the block columns did not keep them all, in a table"

# ---- not a report --------------------------------------------------------------
got=$(report ko.test linux 'Disk collection failed: df exited 1 with no output')
assert_equal "Disk collection failed: df exited 1 with no output" "$got" \
	"a collection that failed was not passed on as the client wrote it"

pass "the df report of a disk status is a table, whatever the client padded it with"
