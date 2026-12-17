#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/client/memory-netbsd-sections.sh
#
# The NetBSD client sends memory in three sections (#1066): [meminfo], the
# output of the netbsd-meminfo helper, kept for servers that read only that;
# [vmstat-s], the output of "vmstat -s"; and [sysctl], the output of
# "sysctl hw.physmem64". The server side is
# tests/analysis/memory-netbsd-native.sh.
#
# The block from [meminfo] to [swapctl] is cut out of the script and run with
# the helper, vmstat, sysctl and swapctl stubbed, so it runs on any platform.
#
# Pinned here:
#   - the three sections, in that order, each carrying its tool's output as
#     the tool printed it
#   - vmstat is asked for -s, and sysctl for hw.physmem64 by name

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

ROOT=$(find_root)
SCRIPT="$ROOT/client/xymonclient-netbsd.sh"
[ -f "$SCRIPT" ] || fail "missing $SCRIPT"

work=$(mktempdir)
SNIPPET="$work/memory-sections.sh"
STUBS="$work/bin"
mkdir -p "$STUBS" "$work/home/bin"

# From [meminfo] up to, not including, [swapctl]; /sbin/swapctl is not run.
sed -n '/^echo "\[meminfo\]"/,/^echo "\[swapctl\]"/p' "$SCRIPT" | sed '$d' > "$SNIPPET"
grep -q 'echo "\[meminfo\]"' "$SNIPPET" || fail "could not cut the memory block out of $SCRIPT"

cat > "$work/home/bin/netbsd-meminfo" <<'EOF'
#!/bin/sh
printf 'Total:2031\nFree:1000\nSwaptotal:2048\nSwapused:0\n'
EOF
cat > "$STUBS/vmstat" <<'EOF'
#!/bin/sh
[ "$*" = "-s" ] || { echo "vmstat: unexpected arguments: $*" >&2; exit 1; }
printf '       4096 bytes per page\n     131072 pages free\n     262144 swap pages\n'
EOF
cat > "$STUBS/sysctl" <<'EOF'
#!/bin/sh
[ "$*" = "hw.physmem64" ] || { echo "sysctl: unexpected arguments: $*" >&2; exit 1; }
echo 'hw.physmem64 = 1073741824'
EOF
chmod +x "$work/home/bin/netbsd-meminfo" "$STUBS/vmstat" "$STUBS/sysctl"

out=$(env PATH="$STUBS:$PATH" XYMONHOME="$work/home" sh "$SNIPPET" 2>"$work/stderr.log") \
	|| fail "the memory block failed: $(cat "$work/stderr.log")"

want='[meminfo]
Total:2031
Free:1000
Swaptotal:2048
Swapused:0
[vmstat-s]
       4096 bytes per page
     131072 pages free
     262144 swap pages
[sysctl]
hw.physmem64 = 1073741824'
assert_equal "$want" "$out" \
	"the memory block must send [meminfo], then vmstat -s and sysctl hw.physmem64 as they print"

pass "xymonclient-netbsd.sh sends [meminfo], [vmstat-s] and [sysctl], each as its tool prints it"
