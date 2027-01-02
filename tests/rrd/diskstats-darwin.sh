#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/rrd/diskstats-parse.sh
#
# Compiles and runs diskstats-darwin-harness.c, which drives the real
# do_diskstats.c with the RRD plumbing stubbed. Fails if the /proc/diskstats
# field mapping is wrong, or if a partition, a pseudo/removable device, or a
# device with an unsafe name is turned into a diskio RRD.

set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)

if [ -r "$here/../lib/assert.sh" ]; then
	# shellcheck source=tests/lib/assert.sh
	. "$here/../lib/assert.sh"
else
	fail() { printf 'FAIL: %s\n' "$*" >&2; exit 1; }
	skip() { printf 'SKIP: %s\n' "$*" >&2; exit 77; }
	require_cc() { CC=${CC:-cc}; command -v "$CC" >/dev/null 2>&1 || skip "no C compiler available (CC=$CC)"; }
	asan_usable() { return 1; }
fi

require_cc

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

harness="$work/diskstats-parse"
if ! asan_usable || ! "$CC" -g -O1 -fsanitize=address,undefined -o "$harness" \
		"$here/diskstats-darwin-harness.c" 2>"$work/cc-asan.log"; then
	"$CC" -g -O1 -o "$harness" "$here/diskstats-darwin-harness.c" 2>"$work/cc.log" \
		|| { cat "$work/cc.log" >&2; fail "harness does not compile"; }
fi

if ! ASAN_OPTIONS="detect_leaks=0${ASAN_OPTIONS:+:$ASAN_OPTIONS}" \
		"$harness" "$here/../fixtures/diskstats-darwin-ioreg.txt" >"$work/run.log" 2>&1; then
	cat "$work/run.log" >&2
	fail "do_diskstats.c macOS ioreg parsing is broken (see output above)"
fi

pass "do_diskstats.c parses macOS ioreg IOKit statistics into one diskio RRD per disk"
