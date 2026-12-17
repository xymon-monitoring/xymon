#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/analysis/memory-openbsd-native.sh
#
# The OpenBSD backend takes memory from the tools' own output (#1066): the
# client sends "vmstat -s" in [vmstat-s] and "sysctl hw.physmem" in [sysctl].
# A client before it sent [meminfo], the output of its openbsd-meminfo helper,
# which read physmem into 32 bits, so above 4 GiB its Total: wrapped (6127 MB
# showed as 2031) and the used figure went negative; the server still reads
# [meminfo] from such a client. The sysctl command prints the whole value.
#
#   Total          hw.physmem, in MB
#   Real/Physical  Total less "pages free" times "bytes per page"
#   Swap/Page      "swap pages in use" of "swap pages", times the page size
#
# Pinned here, through the real xymond_client in --local --no-update mode:
#
#   - [vmstat-s] and [sysctl] give the two rows with the figures above, and win
#     over a [meminfo] sent with them, wrapped Total: included
#   - "pages free" is not taken from "pages freed by pagedaemon", nor
#     hw.physmem from a longer name that starts with it
#   - a figure is read only from a whole line: not from a number on one line
#     and a label on the next, nor from "1073741824x" or "1073741824 bytes"
#   - without [sysctl], with a counter missing, or with figures that cannot be
#     true (more free pages than physical memory, more swap in use than
#     there is, a counter too large to multiply), the backend goes back to
#     [meminfo]; a client with [meminfo]
#     only is read as before

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMOND_CLIENT xymond/xymond_client

work=$(mktempdir)
mkdir -p "$work/home"
: > "$work/analysis.cfg"

# 4 KiB pages. physmem 1073741824 (1024M); 131072 pages free (512M), so 512M
# used (50%); swap 262144 pages (1024M), 26214 in use (102M). The helper lines
# carry other figures, with a wrapped Total:, to show which source was read.
# The decoys come first: a reader matching a prefix would take them.
vmstat_s() {
	cat <<'EOF'
       4096 bytes per page
          7 pages freed by pagedaemon
     262144 pages managed
     131072 pages free
      40000 pages active
     262144 swap pages
EOF
	[ "${1:-}" = noswapinuse ] || echo '      26214 swap pages in use'
}
helper() { printf '[meminfo]\nTotal:2031\nFree:1000\nSwaptotal:2048\nSwapused:0\n'; }
sysctl_() { printf '[sysctl]\nhw.physmemx=1\nhw.physmem=1073741824\n'; }

run() {	# HOST, then the sections on stdin
	{ echo "@@client|1755640000|127.0.0.1|$1.test|openbsd|openbsd|"; cat; echo '@@'; } | env \
		XYMONHOME="$work/home" \
		XYMONTMP="$work" \
		"$XYMOND_CLIENT" --local --no-update --config="$work/analysis.cfg" \
		2>"$work/stderr.log" || fail "xymond_client exited non-zero: $(cat "$work/stderr.log")"
}
memory() {	# the memory status, blanks squeezed
	sed -n "/^status $1,test\\.memory /,/^\$/p" | tr -s ' '
}

out=$( { helper; echo '[vmstat-s]'; vmstat_s; sysctl_; } | run native | memory native)
assert_contains "Real/Physical 512M 1024M 50%" "$out" \
	"physical memory was not taken from [vmstat-s] and [sysctl] (want 512M used of 1024M)"
assert_contains "Swap/Page 102M 1024M" "$out" \
	"swap was not taken from vmstat -s's swap pages (want 102M of 1024M)"
assert_not_contains "2031M" "$out" \
	"the helper's wrapped Total: was used although [sysctl] gave hw.physmem"
assert_not_contains "Actual/Virtual" "$out" \
	"vmstat -s on OpenBSD has no page-cache counter: there is no Actual row to show"

out=$( { helper; echo '[vmstat-s]'; vmstat_s; } | run nosysctl | memory nosysctl)
assert_contains "Real/Physical 1031M 2031M" "$out" \
	"without [sysctl], the backend must go back to [meminfo] as it is"

out=$( { helper; echo '[vmstat-s]'; vmstat_s noswapinuse; sysctl_; } | run nocounter | memory nocounter)
assert_contains "Real/Physical 1031M 2031M" "$out" \
	"with a counter missing from [vmstat-s], the backend must go back to [meminfo]"

# A number alone on its line, its label on the next: not a vmstat -s line, so
# "swap pages in use" is missing and the backend goes back to [meminfo].
out=$( { helper; echo '[vmstat-s]'; vmstat_s noswapinuse; printf '      26214\nswap pages in use\n'; sysctl_; } | run split | memory split)
assert_contains "Real/Physical 1031M 2031M" "$out" \
	"a number and a label on two lines were read as one vmstat -s line"

for v in '1073741824x' '1073741824 bytes'; do
	out=$( { helper; echo '[vmstat-s]'; vmstat_s; printf '[sysctl]\nhw.physmem=%s\n' "$v"; } | run junk | memory junk)
	assert_contains "Real/Physical 1031M 2031M" "$out" \
		"hw.physmem was read from \"$v\", not a whole number"
done

out=$( { helper; echo '[vmstat-s]'; vmstat_s | sed 's/131072 pages free/999999 pages free/'; sysctl_; } | run toomuchfree | memory toomuchfree)
assert_contains "Real/Physical 1031M 2031M" "$out" \
	"more free pages than physical memory must not be shown: back to [meminfo]"

out=$( { helper; echo '[vmstat-s]'; vmstat_s | sed 's/262144 swap pages$/9223372036854775807 swap pages/'; sysctl_; } | run hugeswap | memory hugeswap)
assert_contains "Real/Physical 1031M 2031M" "$out" \
	"a swap counter too large to multiply by the page size must not be used: back to [meminfo]"

out=$( { helper; echo '[vmstat-s]'; vmstat_s noswapinuse; echo '     262145 swap pages in use'; sysctl_; } | run swapover | memory swapover)
assert_contains "Real/Physical 1031M 2031M" "$out" \
	"more swap in use than there is must not be shown: back to [meminfo]"

out=$(helper | run old | memory old)
assert_contains "Real/Physical 1031M 2031M" "$out" \
	"a client with [meminfo] only must be read as before"
assert_contains "Swap/Page 0M 2048M" "$out" \
	"a client with [meminfo] only must keep its swap row"

pass "OpenBSD memory comes from vmstat -s and sysctl hw.physmem, and from the helper's [meminfo] when they are not there"
