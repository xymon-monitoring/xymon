#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/analysis/memory-solaris-native.sh
#
# The Solaris backend takes free memory from the tool's own output (#1066):
# [vmstat], "vmstat 300 2" as the client already sends it, headings included,
# its "free" column found by its heading on the last row. Free memory is a
# current value, so that row is as good as [memory], the last row of
# "vmstat 1 2" read by position. Only from a global zone, the one that sends
# [swaplist]: in a non-global zone vmstat's free is the whole system's. Such a
# zone sends [prstat-Z], "prstat -Z" as it prints, whose RSS is what the zone
# uses, or from an older client [memory] with its free memory worked out.
#
# Pinned here, through the real xymond_client in --local --no-update mode:
#
#   - global zone: free memory is the "free" column of [vmstat]'s last row,
#     whatever column it is, and wins over [memory]
#   - a non-global zone: the RSS on the zone's row of [prstat-Z], not that of
#     the process above it, in K, M or G, wins over the system's [vmstat]
#   - no [swaplist], no [prstat-Z] (an older client's zone): [memory], as before
#   - [memory] is "vmstat 1 2" as it prints, read by its heading, or from an
#     older client its last row alone
#   - no [vmstat] (the first run after the client starts), a table without a
#     "free" heading, or a last row that does not have as many columns as the
#     heading: back to [memory]
#   - an upgraded global zone sends no [memory] when [vmstat] is there: a
#     [vmstat] it cannot read then gives a yellow memory status naming the
#     missing "free" column, instead of no status

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMOND_CLIENT xymond/xymond_client

work=$(mktempdir)
mkdir -p "$work/home"
: > "$work/analysis.cfg"

# 6144M of memory. [vmstat]'s last row has 2097152K free (2048M), so 4096M
# used (66%); its first row, the averages since boot, has other figures, to
# show the last row is read. [memory] has 1048576K free (1024M), so 5120M
# used: it shows which was read.
prtconf() { printf '[prtconf]\nSystem Configuration:  Oracle Corporation  i86pc\nMemory size: 6144 Megabytes\n'; }
memory() { printf '[memory]\n 0 0 0 6423664 1048576 12 62 0  0  0  0  0  0  0  0  0  570  137  252  0  0 100\n'; }
vmstat() {
	echo '[vmstat]'
	echo ' kthr      memory            page            disk          faults      cpu'
	echo ' r b w   swap  free  re  mf pi po fr de sr b0 s0 -- --   in   sy   cs us sy id'
	echo ' 0 0 0 6259632 3145728 5614 19178 13 0 0 0 0 468 1 0 0 3795 102077 32046 9 15 76'
	echo ' 0 0 0 6434968 2097152 12 62 0  0  0  0  0 173 0  0  0  770  204  599  0  1 99'
}
swap() { printf '[swap]\ntotal: 187960k bytes allocated + 115824k reserved = 303784k used, 6424228k available\n'; }
swaplist() {
	printf '[swaplist]\nswapfile                 dev            swaplo      blocks        free encrypted\n'
	printf '/dev/zvol/dsk/rpool/swap 223,1               0     4194304     4194304       yes\n'
}

run() {	# HOST, then the sections on stdin
	{ echo "@@client|1755640000|127.0.0.1|$1.test|sunos|solaris|"; cat; echo '@@'; } | env \
		XYMONHOME="$work/home" \
		XYMONTMP="$work" \
		"$XYMOND_CLIENT" --local --no-update --config="$work/analysis.cfg" \
		2>"$work/stderr.log" || fail "xymond_client exited non-zero: $(cat "$work/stderr.log")"
}
mem() {	# the memory status, blanks squeezed. In --local mode the vmstat data
	# message ends without a newline, so the status can start mid-line.
	awk -v s="status $1,test.memory " 'f && /^$/ { exit } { i = index($0, s) } i { $0 = substr($0, i); f = 1 } f' | tr -s ' '
}

out=$( { prtconf; memory; swap; swaplist; vmstat; } | run global | mem global)
assert_contains "Real/Physical 4096M 6144M" "$out" \
	"a global zone's free memory was not taken from the last row of [vmstat] (want 4096M used of 6144M)"

out=$( { prtconf; swap; swaplist; vmstat; } | run vmstatonly | mem vmstatonly)
assert_contains "Real/Physical 4096M 6144M" "$out" \
	"a global zone's [vmstat] without [memory] must be enough"

out=$( { prtconf; memory; swap; vmstat; } | run zone | mem zone)
assert_contains "Real/Physical 5120M 6144M" "$out" \
	"without [swaplist] (a non-global zone), free memory must come from [memory], the zone's"

prstatz() {	# the zone's RSS
	echo '[prstat-Z]'
	echo '   PID USERNAME  SIZE   RSS STATE   PRI NICE      TIME  CPU PROCESS/NLWP       '
	echo ' 12345 root     4512K 3180K cpu0     59    0   0:00:00 0.0% prstat/1'
	echo 'ZONEID    NPROC  SWAP   RSS MEMORY      TIME  CPU ZONE                        '
	echo "     1       30  100M  $1   8.3%   0:00:01 0.1% myzone                      "
	echo 'Total: 30 processes, 200 lwps, load averages: 0.01, 0.02, 0.03'
}
n=0
for want in "512M 512M" "9216K 9M" "2G 2048M" "1.5G 1536M"; do
	n=$((n+1))
	out=$( { prtconf; prstatz "${want% *}"; swap; vmstat; } | run "zone$n" | mem "zone$n")
	assert_contains "Real/Physical ${want#* } 6144M" "$out" \
		"a zone whose RSS is ${want% *} must be shown as using ${want#* }"
done
n=0
for bad in 512 -5M unknown 512MB 99G; do
	n=$((n+1))
	out=$( { prtconf; prstatz "$bad"; swap; vmstat; } | run "badzone$n" | mem "badzone$n")
	assert_contains "status badzone$n,test.memory yellow" "$out" "an RSS of $bad must give a yellow memory status"
	assert_contains "[prstat-Z] has no usable RSS for the zone" "$out" "an RSS of $bad must be named as what is missing"
done
out=$( { prtconf; printf '[prstat-Z]\nZONEID NPROC SWAP RSS'; } | { cat; echo; swap; } | run cutzone | mem cutzone)
assert_contains "[prstat-Z] has no usable RSS for the zone" "$out" "a [prstat-Z] cut after its heading must be said to be unreadable"

out=$( { prtconf; memory; swap; swaplist; } | run firstrun | mem firstrun)
assert_contains "Real/Physical 5120M 6144M" "$out" \
	"without [vmstat] (the first run), free memory must come from [memory]"

out=$( { prtconf; vmstat | sed 's/^\[vmstat\]/[memory]/; s/^ r b w   swap  free /  r b w   free  swap /; s/6434968 2097152/2097152 6434968/'; swap; swaplist; } | run firsttable | mem firsttable)
assert_contains "Real/Physical 4096M 6144M" "$out" \
	"without [vmstat], a [memory] with its headings must be read by them, on its last row"

out=$( { prtconf; memory; swap; swaplist; vmstat | sed 's/^ r b w   swap  free /  r b w   free  swap /; s/6434968 2097152/2097152 6434968/'; } | run moved | mem moved)
assert_contains "Real/Physical 4096M 6144M" "$out" \
	"the free column must be found by its heading, not by its position"

out=$( { prtconf; memory; swap; swaplist; vmstat | sed 's/  free / avail /'; } | run noheading | mem noheading)
assert_contains "Real/Physical 5120M 6144M" "$out" \
	"a table without a free heading must not be used: back to [memory]"

out=$( { prtconf; memory; swap; swaplist; vmstat | sed '$s/ 99$//'; } | run short | mem short)
assert_contains "Real/Physical 5120M 6144M" "$out" \
	"a last row with fewer columns than the heading must not be used: back to [memory]"

# An upgraded global zone sends no [memory] when [vmstat] is there: nothing
# to go back to. The memory status then says what was not found, yellow.
out=$( { prtconf; swap; swaplist; vmstat | sed 's/  free / avail /'; } | run nofree | mem nofree)
assert_contains "status nofree,test.memory yellow" "$out" \
	"a [vmstat] without a free heading and no [memory] must give a yellow memory status, not none"
assert_contains '[vmstat] has no readable "free" column on its last row' "$out" \
	"the memory status must name the column it did not find"
assert_contains 'memory not computed: [vmstat] has no readable "free" column' "$(cat "$work/stderr.log")" \
	"the missing column must be logged too"

pass "Solaris free memory comes from [vmstat] by its heading in a global zone, the zone's own from [prstat-Z], from [memory] otherwise, and says what is missing when there is no [memory]"
