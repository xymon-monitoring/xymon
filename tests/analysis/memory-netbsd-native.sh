#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/analysis/memory-netbsd-native.sh
#
# The NetBSD backend takes memory from the tools' own output (#1066): the
# client sends "vmstat -s" in [vmstat-s] and "sysctl hw.physmem64" in [sysctl];
# a client before it sent [meminfo], the output of its netbsd-meminfo helper,
# which the server still reads from such a client. NetBSD fills free memory
# with the page cache, so
# Real/Physical sits near 100% on a host that has run for a while; the native
# counters give the memory in use without it as well.
#
#   Total           hw.physmem64, in MB
#   Real/Physical   Total less "pages free" times "bytes per page"
#   Actual/Virtual  Total less the free, "cached file" and "cached executable"
#                   pages, times the page size
#   Swap/Page       "swap pages in use" of "swap pages", times the page size
#
# Pinned here, through the real xymond_client in --local --no-update mode:
#
#   - [vmstat-s] and [sysctl] give the three rows with the figures above, and
#     win over a [meminfo] sent with them
#   - "pages free" is not taken from "pages freed by daemon", nor hw.physmem64
#     from a longer name that starts with it
#   - without [sysctl], with a counter missing, or with figures that cannot be
#     true (more free and cached pages than physical memory, even when their
#     sum does not fit in 64 bits; more swap in use than there is), the
#     backend goes back to [meminfo]; a client with
#     [meminfo] only is read as before, without an Actual/Virtual row
#   - an upgraded client sends no [meminfo]: each row then comes from its own
#     figures; with one missing ("cached file pages", a swap line), the other
#     rows are shown and judged, the status is at least yellow and names what
#     is missing; with no row possible ("pages free", hw.physmem64), the
#     status is yellow and says why, instead of no status

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMOND_CLIENT xymond/xymond_client

work=$(mktempdir)
mkdir -p "$work/home"
: > "$work/analysis.cfg"

# 4 KiB pages. physmem 1073741824 (1024M); 131072 pages free (512M), so 512M
# used (50%); 25600 file pages (100M) and 12800 executable pages (50M), so
# 1024 - 662 = 362M actual (35%); swap 262144 pages (1024M), 26214 in use
# (102M). The helper lines carry other figures, to show which source was read.
# The decoys come first: a reader matching a prefix would take them.
vmstat_s() {
	cat <<'EOT'
     4096 bytes per page
        7 pages freed by daemon
   262144 pages managed
   131072 pages free
    25600 cached file pages
    12800 cached executable pages
   262144 swap pages
EOT
	[ "${1:-}" = noswapinuse ] || echo '    26214 swap pages in use'
}
helper() { printf '[meminfo]\nTotal:2031\nFree:1000\nSwaptotal:2048\nSwapused:0\n'; }
sysctl_() { printf '[sysctl]\nhw.physmem64x = 1\nhw.physmem64 = 1073741824\n'; }

run() {	# HOST, then the sections on stdin
	{ echo "@@client|1755640000|127.0.0.1|$1.test|netbsd|netbsd|"; cat; echo '@@'; } | env \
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
assert_contains "Actual/Virtual 362M 1024M 35%" "$out" \
	"the memory in use without the page cache was not computed (want 362M of 1024M)"
assert_contains "Swap/Page 102M 1024M" "$out" \
	"swap was not taken from vmstat -s's swap pages (want 102M of 1024M)"
assert_not_contains "2031M" "$out" \
	"the helper's figures were used although [vmstat-s] and [sysctl] were there"

out=$( { helper; echo '[vmstat-s]'; vmstat_s; } | run nosysctl | memory nosysctl)
assert_contains "Real/Physical 1031M 2031M" "$out" \
	"without [sysctl], the backend must go back to [meminfo] as it is"

out=$( { helper; echo '[vmstat-s]'; vmstat_s noswapinuse; sysctl_; } | run nocounter | memory nocounter)
assert_contains "Real/Physical 1031M 2031M" "$out" \
	"with a counter missing from [vmstat-s], the backend must go back to [meminfo]"

out=$( { helper; echo '[vmstat-s]'; vmstat_s | sed 's/25600 cached file pages/200000 cached file pages/'; sysctl_; } | run toomuchcache | memory toomuchcache)
assert_contains "Real/Physical 1031M 2031M" "$out" \
	"more free and cached pages than physical memory must not be shown: back to [meminfo]"

# Each count alone fits; their sum does not fit in 64 bits. Adding them up
# before comparing would wrap round and pass.
out=$( { helper; printf '[vmstat-s]\n1 bytes per page\n4000000000000000000 pages free\n4000000000000000000 cached file pages\n4000000000000000000 cached executable pages\n0 swap pages\n0 swap pages in use\n[sysctl]\nhw.physmem64 = 9000000000000000000\n'; } | run sumover | memory sumover)
assert_contains "Real/Physical 1031M 2031M" "$out" \
	"counts whose sum does not fit in 64 bits must not be used: back to [meminfo]"

out=$( { helper; echo '[vmstat-s]'; vmstat_s noswapinuse; echo '   262145 swap pages in use'; sysctl_; } | run swapover | memory swapover)
assert_contains "Real/Physical 1031M 2031M" "$out" \
	"more swap in use than there is must not be shown: back to [meminfo]"

out=$(helper | run old | memory old)
assert_contains "Real/Physical 1031M 2031M" "$out" \
	"a client with [meminfo] only must be read as before"
assert_contains "Swap/Page 0M 2048M" "$out" \
	"a client with [meminfo] only must keep its swap row"
assert_not_contains "Actual/Virtual" "$out" \
	"the helper has no figure for the memory in use without the cache: no Actual row"


# An upgraded client sends no [meminfo] to go back to. Each row comes from its
# own figures: with one missing, the other rows are shown and judged, the
# status is at least yellow and names what is missing, as a df column the
# server does not find does. With no row possible, the status says why.
out=$( { echo '[vmstat-s]'; vmstat_s | grep -v 'cached file pages'; sysctl_; } | run nofile | memory nofile)
assert_contains "status nofile,test.memory yellow" "$out" \
	"a [vmstat-s] without \"cached file pages\" and no [meminfo] must give a yellow memory status, not none"
assert_contains "Real/Physical 512M 1024M 50%" "$out" \
	"Real/Physical needs no cached pages: it must still be shown"
assert_contains "Swap/Page 102M 1024M" "$out" \
	"Swap/Page needs no cached pages: it must still be shown"
assert_not_contains "Actual/Virtual 362M" "$out" \
	"without \"cached file pages\" there must be no Actual/Virtual row"
assert_contains '[vmstat-s] has no readable line "cached file pages": no Actual/Virtual row' "$out" \
	"the memory status must name the line it did not find, and the row left out"
assert_contains 'memory incomplete: [vmstat-s] has no readable line "cached file pages"' "$(cat "$work/stderr.log")" \
	"the missing line must be logged too"

out=$( { echo '[vmstat-s]'; vmstat_s noswapinuse; sysctl_; } | run noinuse | memory noinuse)
assert_contains "Actual/Virtual 362M 1024M 35%" "$out" \
	"Actual/Virtual needs no swap figure: it must still be shown"
assert_not_contains "Swap/Page 102M" "$out" \
	"without \"swap pages in use\" there must be no Swap/Page row"
assert_contains '[vmstat-s] has no readable line "swap pages in use": no Swap/Page row' "$out" \
	"the memory status must name the swap line it did not find"

out=$( { echo '[vmstat-s]'; vmstat_s | sed 's/25600 cached file pages/200000 cached file pages/'; sysctl_; } | run untrue | memory untrue)
assert_contains "Real/Physical 512M 1024M" "$out" \
	"cached pages that cannot be true must leave Real/Physical shown"
assert_contains "more free and cached pages in [vmstat-s] than memory: no Actual/Virtual row" "$out" \
	"cached pages that cannot be true must be said, and their row left out"

# A row that is shown is judged as always: over its threshold, its colour wins.
echo 'MEMPHYS 30 40' > "$work/strict.cfg"
out=$( { echo "@@client|1755640000|127.0.0.1|strict.test|netbsd|netbsd|"; echo '[vmstat-s]'; vmstat_s | grep -v 'cached file pages'; sysctl_; echo '@@'; } | env \
	XYMONHOME="$work/home" XYMONTMP="$work" \
	"$XYMOND_CLIENT" --local --no-update --config="$work/strict.cfg" 2>/dev/null | memory strict)
assert_contains "status strict,test.memory red" "$out" \
	"Real/Physical at 50% against MEMPHYS 30 40 must make the status red, even with a row left out"

out=$( { echo '[vmstat-s]'; vmstat_s | grep -v 'pages free'; sysctl_; } | run nofree | memory nofree)
assert_contains "status nofree,test.memory yellow" "$out" \
	"without \"pages free\" no row can be computed: a yellow memory status, not none"
assert_contains 'Memory data unreadable' "$out" \
	"without \"pages free\" the status must say the memory data is unreadable"
assert_contains '[vmstat-s] has no readable line "pages free"' "$out" \
	"the memory status must name the line it did not find"

out=$( { echo '[vmstat-s]'; vmstat_s; } | run onlyvmstat | memory onlyvmstat)
assert_contains "[sysctl] has no hw.physmem64" "$out" \
	"[vmstat-s] without [sysctl] and no [meminfo] must say that hw.physmem64 is missing"

out=$(sysctl_ | run onlysysctl | memory onlysysctl)
assert_contains "[sysctl] came without [vmstat-s]" "$out" \
	"[sysctl] alone must say that [vmstat-s] is missing"

pass "NetBSD memory comes from [vmstat-s] and [sysctl], back to [meminfo] when it cannot, and shows what it can, naming what is missing, when there is no [meminfo]"
