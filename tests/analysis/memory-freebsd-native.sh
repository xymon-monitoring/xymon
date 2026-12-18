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
#     [vmtotal] as well, or without a whole hw.physmem, the memory status is
#     yellow and names what it did not find, rather than 0 used or no status
#   - swap only from [swapinfo]: without it, no Swap/Page row and a note, not
#     0 of 0; with no swap configured (header alone), 0 of 0 is shown; with two
#     devices, swapinfo's totals line is not counted again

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
assert_contains "status nofree,test.memory yellow" "$out" \
	"without [vmtotal] or [meminfo] free memory is unknown: a yellow memory status, not 0 used and not none"
assert_contains "no [vmtotal] section: free memory not found" "$out" \
	"the memory status must say that [vmtotal] is missing"
assert_not_contains "Real/Physical" "$out" \
	"without free memory there must be no Real/Physical row (it would show 0 used)"
assert_contains "memory not computed: no [vmtotal] section" "$(cat "$work/stderr.log")" \
	"the missing section must be logged too"

out=$( { sysctl_; rest | grep -v '^Free Memory'; } | run nofreeline | memory nofreeline)
assert_contains '[vmtotal] has no "Free Memory" line' "$out" \
	"a [vmtotal] without its Free Memory line must be named"

out=$( { sysctl_ '1073741824x'; rest; } | run badtotal | memory badtotal)
assert_contains "status badtotal,test.memory yellow" "$out" \
	"a hw.physmem that is not a whole number, with no [meminfo], must give a yellow memory status"
assert_contains "[sysctl] has no hw.physmem" "$out" \
	"the memory status must say that hw.physmem was not found"

# Swap only from what [swapinfo] says. Without the section, swap is not known:
# no Swap/Page row and a note, not 0 of 0. With no swap configured, swapinfo
# prints its header alone: 0 of 0 is true and shown. With two devices it ends
# with a totals line (pstat(8)), which must not be counted again.
vmt() { printf '[vmtotal]\nSystem wide totals computed every five seconds: (values in kilobytes)\n===\nFree Memory:\t524288K\n'; }
out=$( { sysctl_; vmt; } | run noswapinfo | memory noswapinfo)
assert_contains "status noswapinfo,test.memory yellow" "$out" \
	"without [swapinfo] swap is not known: a yellow memory status"
assert_contains "Real/Physical 512M 1024M 50%" "$out" \
	"without [swapinfo] Real/Physical must still be shown"
assert_not_contains "Swap/Page 0M" "$out" \
	"without [swapinfo] there must be no Swap/Page row of 0 of 0"
assert_contains "no [swapinfo] section: no Swap/Page row" "$out" \
	"the memory status must say that [swapinfo] is missing"

out=$( { sysctl_; vmt; printf '[swapinfo]\nDevice          1K-blocks     Used    Avail Capacity\n'; } | run noswap | memory noswap)
assert_contains "status noswap,test.memory green" "$out" \
	"a host with no swap configured must stay green"
assert_contains "Swap/Page 0M 0M 0%" "$out" \
	"a host with no swap configured has 0 of 0: it must be shown"

out=$( { sysctl_; vmt; printf '[swapinfo]\nDevice          1K-blocks     Used    Avail Capacity\n/dev/ada0p3       1048576   102400   946176    10%%\n/dev/ada1p3       1048576        0  1048576     0%%\nTotal             2097152   102400  1994752     5%%\n'; } | run twodev | memory twodev)
assert_contains "Swap/Page 100M 2048M" "$out" \
	"with two swap devices the totals line must not be counted again (want 100M of 2048M, not of 4096M)"

out=$( { sysctl_; vmt; printf '[swapinfo]\nDevice          1K-blocks     Used    Avail Capacity\nswapinfo: something went wrong\n'; } | run badswap | memory badswap)
assert_contains "[swapinfo] has a line that cannot be read: no Swap/Page row" "$out" \
	"a [swapinfo] line that cannot be read must be said, and no Swap/Page row shown"

pass "FreeBSD's memory total comes from sysctl hw.physmem, from the helper's [meminfo] when it is not there, and says what is missing when there is no [meminfo]"
