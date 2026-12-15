#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/server/solaris-disk-available-column.sh
#
# The Solaris [df] handler finds the free-space column by name. Traditional
# `df -k` (UFS) heads it "avail", but Solaris 11 with a ZFS root runs
# `df -F zfs -k` and heads it "Available" -- a different token, and
# selectcolumn() matches whole-token, exact-length, so "avail" does not find
# "Available". The handler then read no free column at all: a rule in units
# (DISK ... U) could not be checked and the filesystem went yellow, and the
# free-space figure was lost, on every ZFS-root Solaris 11 host. The capacity
# column is "Capacity"/"capacity" either way, so percent rules kept working,
# which is why it stayed hidden. (darwin already accepts "Avail|Available".)
#
# Pinned here, by driving the real xymond_client in --local --no-update mode
# against a Solaris report whose [df] uses the ZFS "Available" header:
#
#   - /full (0 units free) is red and says "(0 units free)" -- the free column
#     was read, not reported missing
#   - /export (600000 units free, above the 1000U/500U rule) stays non-red --
#     the column's value is read, not treated as 0
#   - neither says the free column is missing

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMOND_CLIENT xymond/xymond_client

work=$(mktempdir)
mkdir -p "$work/home"
cat > "$work/analysis.cfg" <<'CFG'
HOST=sol.test
	DISK * 1000U 500U
CFG

out=$(printf '%s' '@@client|1755640000|127.0.0.1|sol.test|sunos|sunos|
[df]
Filesystem 1024-blocks Used Available Capacity Mounted on
rpool/export 206160192 6000000 600000 91% /export
rpool/full 206160192 206160192 0 100% /full
@@
' | env \
	XYMONHOME="$work/home" \
	XYMONTMP="$work" \
	"$XYMOND_CLIENT" --local --no-update --config="$work/analysis.cfg" \
	2>"$work/stderr.log") || fail "xymond_client exited non-zero: $(cat "$work/stderr.log")"

# status HOST TEST: the one status HOST got for TEST, cut out of the combo $out.
status()
{
	printf '%s\n' "$out" | awk -v want="status $(printf '%s' "$1" | tr . ,).$2 " '
		{ sub(/^[ \t]+/, "") }
		/^status/ { p = (index($0, want) == 1) }
		p'
}

s=$(status sol.test disk)
assert_match "^status sol,test\.disk red " "$s" \
	"the full filesystem did not turn the disk status red; was the Available free column read?"
assert_contains "/full (0 units free)" "$s" \
	"the full filesystem lost its '(0 units free)' line -- the Available free column was not read"
assert_contains "has reached the PANIC level" "$s" \
	"the full filesystem lost its PANIC line"
assert_not_contains "is checked in units free" "$s" \
	"the handler still reports the free column missing; it must accept the ZFS 'Available' header"
assert_not_contains "&red /export (" "$s" \
	"/export went red though it has 600000 units free -- the Available column was read as 0, not its value"

pass "the Solaris [df] handler reads the ZFS 'Available' free column, by value, like 'avail'"
