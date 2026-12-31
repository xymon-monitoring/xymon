#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/client/memory-solaris-sections.sh
#
# The server reads a Solaris global zone's free memory from [vmstat], the
# background "vmstat 300 2" of the last run, by its heading (#1066). So a
# global zone sends [memory], "vmstat 1 2" as it prints, only when there is no
# such sample: on the first run, or when the sample has not finished in
# time. A non-global zone sends [prstat-Z] as prstat prints it, and no
# [memory]: the server works the zone's memory out. The server side is tests/analysis/memory-solaris-native.sh.
#
# The block from [prtconf] to [swap] is cut out of the script and run with
# vmstat, prtconf, swap and prstat stubbed, so it runs on any platform.
#
# Pinned here:
#   - global zone, a vmstat sample waiting: no [memory], and vmstat not run
#   - global zone, no sample: [memory] is vmstat 1 2's whole output, vmstat run once
#   - non-global zone: [prstat-Z] is the whole output, no [memory], vmstat not run

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

ROOT=$(find_root)
SCRIPT="$ROOT/client/xymonclient-sunos.sh"
[ -f "$SCRIPT" ] || fail "missing $SCRIPT"

work=$(mktempdir)
SNIPPET="$work/memory-sections.sh"
STUBS="$work/bin"
mkdir -p "$STUBS" "$work/tmp"

# From [prtconf] up to, not including, [swap]. prtconf is called by its path.
sed -n '/^echo "\[prtconf\]"/,/^echo "\[swap\]"/p' "$SCRIPT" | sed '$d' \
	| sed -e "s#/usr/sbin/prtconf#$STUBS/prtconf#g" > "$SNIPPET"
grep -q 'vmstat 1 2' "$SNIPPET" || fail "could not cut the memory block out of $SCRIPT"

cat > "$STUBS/vmstat" <<'EOF'
#!/bin/sh
[ "$*" = "1 2" ] || { echo "vmstat: unexpected arguments: $*" >&2; exit 1; }
echo x >> "$VMSTAT_RUNS"
echo ' kthr      memory            page            disk          faults      cpu'
echo ' r b w   swap  free  re  mf pi po fr de sr b0 s0 -- --   in   sy   cs us sy id'
echo ' 0 0 0 6259632 3145728 5614 19178 13 0 0 0 0 468 1 0 0 3795 102077 32046 9 15 76'
echo ' 0 0 0 6434968 2097152 12 62 0  0  0  0  0 173 0  0  0  770  204  599  0  1 99'
EOF
cat > "$STUBS/prtconf" <<'EOF'
#!/bin/sh
echo 'Memory size: 6144 Megabytes'
EOF
cat > "$STUBS/swap" <<'EOF'
#!/bin/sh
echo 'total: 187960k bytes allocated + 115824k reserved = 303784k used, 6424228k available'
EOF
cat > "$STUBS/prstat" <<'EOF'
#!/bin/sh
[ "$*" = "-Z -n 1,1 1 1" ] || { echo "prstat: unexpected arguments: $*" >&2; exit 1; }
echo '   PID USERNAME  SIZE   RSS STATE   PRI NICE      TIME  CPU PROCESS/NLWP       '
echo ' 12345 root     4512K 3180K cpu0     59    0   0:00:00 0.0% prstat/1'
echo 'ZONEID    NPROC  SWAP   RSS MEMORY      TIME  CPU ZONE                        '
echo '     1       30  100M  512M   8.3%   0:00:01 0.1% myzone                      '
echo 'Total: 30 processes, 200 lwps, load averages: 0.01, 0.02, 0.03'
EOF
command -v nawk >/dev/null 2>&1 || ln -s "$(command -v awk)" "$STUBS/nawk"
chmod +x "$STUBS/vmstat" "$STUBS/prtconf" "$STUBS/swap" "$STUBS/prstat"

run_block() {	# ZTYPE
	: > "$work/vmstat.runs"
	env PATH="$STUBS:$PATH" ZTYPE="$1" XYMONTMP="$work/tmp" MACHINEDOTS=host.test \
		VMSTAT_RUNS="$work/vmstat.runs" sh "$SNIPPET" 2>"$work/stderr.log" \
		|| fail "the memory block failed in a $1 zone: $(cat "$work/stderr.log")"
}

: > "$work/tmp/xymon_vmstat.host.test"
out=$(run_block global)
assert_not_contains "[memory]" "$out" \
	"a global zone with a vmstat sample waiting must not send [memory]: [vmstat] carries free memory"
assert_equal 0 "$(grep -c . "$work/vmstat.runs" || true)" \
	"a global zone with a vmstat sample waiting must not run vmstat 1 2"

rm -f "$work/tmp/xymon_vmstat.host.test"
out=$(run_block global)
assert_contains "[memory]
 kthr      memory            page            disk          faults      cpu
 r b w   swap  free  re  mf pi po fr de sr b0 s0 -- --   in   sy   cs us sy id
 0 0 0 6259632 3145728 5614 19178 13 0 0 0 0 468 1 0 0 3795 102077 32046 9 15 76
 0 0 0 6434968 2097152 12 62 0  0  0  0  0 173 0  0  0  770  204  599  0  1 99" "$out" \
	"a global zone without a vmstat sample must send vmstat 1 2 in [memory] as it prints"
assert_equal 1 "$(grep -c . "$work/vmstat.runs")" "vmstat 1 2 must run once"

out=$(run_block myzone)
assert_contains "[prstat-Z]
$("$STUBS/prstat" -Z -n 1,1 1 1)" "$out" "a non-global zone must send prstat -Z's output as it is"
assert_not_contains "[memory]" "$out" "a non-global zone must not send a [memory] it computed"
assert_equal 0 "$(grep -c . "$work/vmstat.runs" || true)" "a non-global zone has no use for vmstat 1 2"

pass "xymonclient-sunos.sh sends [memory] from a global zone only when no vmstat sample is waiting, and prstat -Z as printed from another"
