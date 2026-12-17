#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/analysis/memory-freebsd-native.sh
#
# The FreeBSD backend takes the memory total from the tool's own output
# (#1066): the client sends "sysctl hw.physmem" in [sysctl]; free memory comes
# from [vmtotal] ("sysctl vm.vmtotal") and swap from [swapinfo] ("swapinfo
# -k"), as before. A client before it sent [meminfo], the output of its
# freebsd-meminfo helper, which the server still reads from such a client.
#
# Pinned here, through the real xymond_client in --local --no-update mode:
#
#   - Total is hw.physmem in MB, and wins over the helper's Total:; used is
#     Total less [vmtotal]'s free memory
#   - hw.physmem is not taken from a longer name that starts with it, nor
#     from a value that is not a whole number
#   - without [sysctl], the total is the helper's, as before
#   - a client with no [meminfo] at all is read from the other three; without
#     [vmtotal] as well, no memory status rather than 0 used

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMOND_CLIENT xymond/xymond_client

work=$(mktempdir)
mkdir -p "$work/home"
: > "$work/analysis.cfg"

# hw.physmem 1073741824 (1024M); [vmtotal] 524288K free (512M), so 512M used
# (50%). The helper says 2031M, to show which total was read: 1519M used.
helper() { printf '[meminfo]\nTotal:2031\nFree:1000\n'; }
sysctl_() { printf '[sysctl]\nhw.physmemx: 1\nhw.physmem: %s\n' "${1:-1073741824}"; }
rest() {
	printf '[vmtotal]\nSystem wide totals computed every five seconds: (values in kilobytes)\n'
	printf '===============================================\n'
	printf 'Shared Real Memory:\t(Total: 15100K Active: 12180K)\n'
	printf 'Free Memory:\t524288K\n'
	printf '[swapinfo]\nDevice          1K-blocks     Used    Avail Capacity\n'
	printf '/dev/ada0p3       2097152   104448  1992704     5%%\n'
}

run() {	# HOST, then the sections on stdin
	{ echo "@@client|1755640000|127.0.0.1|$1.test|freebsd|freebsd|"; cat; echo '@@'; } | env \
		XYMONHOME="$work/home" \
		XYMONTMP="$work" \
		"$XYMOND_CLIENT" --local --no-update --config="$work/analysis.cfg" \
		2>"$work/stderr.log" || fail "xymond_client exited non-zero: $(cat "$work/stderr.log")"
}
memory() {	# the memory status, blanks squeezed
	sed -n "/^status $1,test\\.memory /,/^\$/p" | tr -s ' '
}

out=$( { helper; sysctl_; rest; } | run native | memory native)
assert_contains "Real/Physical 512M 1024M 50%" "$out" \
	"the total was not taken from [sysctl]'s hw.physmem (want 512M used of 1024M)"
assert_contains "Swap/Page 102M 2048M" "$out" \
	"swap must still come from [swapinfo]"

out=$( { helper; rest; } | run nosysctl | memory nosysctl)
assert_contains "Real/Physical 1519M 2031M" "$out" \
	"without [sysctl], the total must be the helper's, as before"

for v in '1073741824x' '1073741824 bytes'; do
	out=$( { helper; sysctl_ "$v"; rest; } | run junk | memory junk)
	assert_contains "Real/Physical 1519M 2031M" "$out" \
		"hw.physmem was read from \"$v\", not a whole number"
done

out=$( { sysctl_; rest; } | run nohelper | memory nohelper)
assert_contains "Real/Physical 512M 1024M 50%" "$out" \
	"a client without [meminfo] must be read from [sysctl], [vmtotal] and [swapinfo]"

out=$( { sysctl_; rest | sed '/^\[vmtotal\]/,/^\[swapinfo\]/{/^\[swapinfo\]/!d;}'; } | run nofree | memory nofree)
[ -z "$out" ] || fail "without [vmtotal] or [meminfo] free memory is unknown: no memory status, got: $out"

pass "FreeBSD's memory total comes from sysctl hw.physmem, and from the helper's [meminfo] when it is not there"
