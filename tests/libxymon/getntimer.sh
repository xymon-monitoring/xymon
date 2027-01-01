#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/libxymon/getntimer.sh
#
# Pins the clock getntimer() reads: the monotonic one, the same as gettimer(),
# so a step of the wall clock moves no timeout or duration, and values of the
# two can be compared. Pins its fallbacks too: CLOCK_REALTIME when that clock
# fails, then gettimeofday().
# getntimer-harness.c compiles the real lib/timing.c on clocks of its own, so
# nothing here depends on the time or on the speed of the host.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

ROOT=$(find_root)
here=$(cd "$(dirname "$0")" && pwd)

require_c_buildenv "$ROOT"
[ -f "$(xymon_lib "$ROOT" libxymonclient.a)" ] \
	|| skip "tree not built (run make first; the post-build CI suite covers this)"

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

build_xymon_libs "$ROOT" "$work/libbuild.log" libxymonclient.a

harness_cflags=$(xymon_cflags "$ROOT")
harness_ldflags=$(xymon_ldflags "$ROOT")
# shellcheck disable=SC2086  # the flag lists are word lists
"$CC" $harness_cflags -iquote "$ROOT/lib" -o "$work/harness" "$here/getntimer-harness.c" \
	"$(xymon_lib "$ROOT" libxymonclient.a)" $harness_ldflags 2>"$work/cc.log" \
	|| { cat "$work/cc.log" >&2; fail "harness does not compile"; }

rc=0
"$work/harness" >"$work/out" 2>&1 || rc=$?
[ "$rc" != 77 ] || skip "this system has no CLOCK_MONOTONIC"
[ "$rc" = 0 ] || { cat "$work/out" >&2; fail "getntimer() reads the wrong clock (see above)"; }

pass "getntimer() reads the monotonic clock, as gettimer() does, and falls back to the wall clock only when that fails"
