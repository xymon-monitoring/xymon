#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/server/memory-linux-meminfo.sh
#
# The Linux backend of xymond_client reads memory from the client's raw
# /proc/meminfo ([meminfo]) when present, and falls back to the cooked `free`
# command ([free]) otherwise. Both must report Physical used as
# MemTotal - MemFree (buff/cache counted as used, as the old `free` and busybox
# do) and Actual used as MemTotal - MemAvailable.
#
# procps-ng 4.0.1 redefined `free`'s "used" column to total-available, so the
# previous "used + buff/cache" double-counted the cache and could exceed total,
# reporting over 100% (#1119). These are the reporter's real numbers, where the
# old logic gave 103%; both paths must now give 98%.
#
# Driven through the real xymond_client in --local --no-update mode (statuses
# print to stdout). Four hosts: [meminfo] only (new client); the new-style
# [free] only (older client, fixed fallback); BOTH sections, which the real
# Linux client always sends -- [meminfo] must win and `free` must not also
# report (#1119 would report twice, the `free` one last); and both sections
# where [meminfo] has no MemAvailable (a pre-3.14 kernel), which is unusable
# and must fall through to [free] rather than report nothing.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMOND_CLIENT xymond/xymond_client

work=$(mktempdir)
mkdir -p "$work/home"
: > "$work/analysis.cfg"

out=$(printf '%s' '@@client|1755640000|127.0.0.1|mi.test|linux|linux|
[meminfo]
MemTotal:        8148520 kB
MemFree:          132124 kB
MemAvailable:    4667680 kB
Buffers:          200000 kB
Cached:          4761628 kB
SwapTotal:       4194268 kB
SwapFree:        4192480 kB
@@
@@client|1755640000|127.0.0.1|fr.test|linux|linux|
[free]
               total        used        free      shared  buff/cache   available
Mem:         8148520     3480840      132124      324184     4961628     4667680
Swap:        4194268        1788     4192480
@@
@@client|1755640000|127.0.0.1|both.test|linux|linux|
[free]
               total        used        free      shared  buff/cache   available
Mem:         8148520     3480840      132124      324184     4961628     4667680
Swap:        4194268        1788     4192480
[meminfo]
MemTotal:        8148520 kB
MemFree:          132124 kB
MemAvailable:    4667680 kB
Buffers:          200000 kB
Cached:          4761628 kB
SwapTotal:       4194268 kB
SwapFree:        4192480 kB
@@
@@client|1755640000|127.0.0.1|noavail.test|linux|linux|
[free]
               total        used        free      shared  buff/cache   available
Mem:         8148520     3480840      132124      324184     4961628     4667680
Swap:        4194268        1788     4192480
[meminfo]
MemTotal:        8148520 kB
MemFree:          132124 kB
Buffers:          200000 kB
Cached:          4761628 kB
SwapTotal:       4194268 kB
SwapFree:        4192480 kB
@@
' | env \
	XYMONHOME="$work/home" \
	XYMONTMP="$work" \
	"$XYMOND_CLIENT" --local --no-update --config="$work/analysis.cfg" \
	2>"$work/stderr.log") || fail "xymond_client exited non-zero: $(cat "$work/stderr.log")"

mi=$(printf '%s\n' "$out" | sed -n '/^status mi,test\.memory /,/^$/p')
fr=$(printf '%s\n' "$out" | sed -n '/^status fr,test\.memory /,/^$/p')
[ -n "$mi" ] || fail "no memory status for the [meminfo] client in: $out"
[ -n "$fr" ] || fail "no memory status for the [free] client in: $out"

# total 8148520 kB = 7957M; MemFree 132124 kB -> physical used = total-free =
# 8016396 kB = 7828M (98%); MemAvailable 4667680 kB -> actual = total-avail =
# 3480840 kB = 3399M (42%); swap used 1788 kB = 1M of 4194268 kB = 4096M (0%).
assert_match 'Real/Physical +7828M +7957M +98%' "$mi" \
	"[meminfo]: Physical used is not MemTotal-MemFree"
assert_match 'Actual/Virtual +3399M +7957M +42%' "$mi" \
	"[meminfo]: Actual used is not MemTotal-MemAvailable"
assert_match 'Swap/Page +1M +4095M +0%' "$mi" \
	"[meminfo]: swap is not SwapTotal-SwapFree over SwapTotal (4194268 kB = 4095M)"
assert_not_contains '10[0-9]%' "$mi" "[meminfo] reported >= 100% physical"

# Same real numbers through the new-style `free` fallback: must match, not 103%.
assert_match 'Real/Physical +7828M +7957M +98%' "$fr" \
	"[free] fallback still adds buff/cache (the >100% bug)"
assert_match 'Actual/Virtual +3399M +7957M +42%' "$fr" \
	"[free] fallback Actual used is wrong"
assert_not_contains '10[0-9]%' "$fr" "[free] fallback reported >= 100% physical (#1119 not fixed)"

# A real client sends both [free] and [meminfo]. [meminfo] must win and `free`
# must NOT also report: exactly one status for the host, and it reads 98%.
# Before the fix the meminfo path cleared its own section pointer, which made
# the `free` guard fire too, so this host got two statuses.
both=$(printf '%s\n' "$out" | sed -n '/^status both,test\.memory /,/^$/p')
nboth=$(printf '%s\n' "$out" | grep -c '^status both,test\.memory ' || true)
assert_equal 1 "$nboth" \
	"both sections: expected one memory status, got $nboth (free ran after meminfo)"
assert_match 'Real/Physical +7828M +7957M +98%' "$both" \
	"both sections: physical used is not MemTotal-MemFree"
assert_not_contains '10[0-9]%' "$both" "both sections reported >= 100% physical"

# Both sections, but [meminfo] has no MemAvailable (a pre-3.14 kernel): it is
# unusable, so the client must fall through to [free], not report nothing.
# Before the fix the non-NULL meminfo pointer suppressed the fallback.
na=$(printf '%s\n' "$out" | sed -n '/^status noavail,test\.memory /,/^$/p')
[ -n "$na" ] || fail "no memory status when [meminfo] lacks MemAvailable; the [free] fallback did not run: $out"
assert_match 'Real/Physical +7828M +7957M +98%' "$na" \
	"no-MemAvailable fallback: physical used is not total-free"
assert_not_contains '10[0-9]%' "$na" "no-MemAvailable fallback reported >= 100% physical"

pass "Linux memory: /proc/meminfo and the free fallback both report total-free physical, never over 100%"
