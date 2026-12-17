#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/analysis/native-readers.sh
#
# xymond_client reads figures out of the tools' own output (#1066) with the
# readers in xymond/client/readers.c: vmstat_s_value() for a "vmstat -s" line
# ("<number> <label>"), sysctl_value() for a "sysctl" line ("name=value",
# "name = value" or "name: value"). The per-OS handlers rely on what they
# promise, so it is pinned here on real lines and the formatting they can
# arrive with:
#   - a name or label matched whole, never a longer one that starts with it
#   - one line at a time: a number and its label on two lines are not a line
#   - a whole number, ending its line: "1073741824x" or "1073741824 bytes" is
#     not one, nor is a number that does not fit; -1 when nothing matches

set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
# shellcheck source=tests/lib/assert.sh
. "$here/../lib/assert.sh"

require_cc

work=$(mktempdir)
harness="$work/native-readers"
if ! asan_usable || ! "$CC" -g -O1 -fsanitize=address,undefined -o "$harness" \
		"$here/native-readers-harness.c" 2>"$work/cc-asan.log"; then
	"$CC" -g -O1 -o "$harness" "$here/native-readers-harness.c" 2>"$work/cc.log" \
		|| { cat "$work/cc.log" >&2; fail "harness does not compile"; }
fi

if ! ASAN_OPTIONS="detect_leaks=0${ASAN_OPTIONS:+:$ASAN_OPTIONS}" "$harness" >"$work/run.log" 2>&1; then
	cat "$work/run.log" >&2
	fail "a reader of native tool output returned a wrong value (see above)"
fi

pass "the readers of vmstat -s and sysctl output match names whole, one line at a time, and only whole numbers"
