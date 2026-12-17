#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/client/memory-openbsd-sections.sh
#
# The OpenBSD client sends memory as the tools print it (#1066): "vmstat -s" in
# [vmstat-s] and "sysctl hw.physmem" in [sysctl]. It no longer sends [meminfo],
# the output of the openbsd-meminfo helper, which read the memory size into 32
# bits; the helper is gone. The server side is
# tests/analysis/memory-openbsd-native.sh.
#
# The block from [vmstat-s] to [swapctl] is cut out of the script and run with
# vmstat and sysctl stubbed, so it runs on any platform.
#
# Pinned here:
#   - [vmstat-s] and [sysctl], in that order, each carrying its tool's output
#     as the tool printed it; vmstat is asked for -s, sysctl for hw.physmem
#   - no [meminfo] section and no call to the helper anywhere in the script

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

ROOT=$(find_root)
SCRIPT="$ROOT/client/xymonclient-openbsd.sh"
[ -f "$SCRIPT" ] || fail "missing $SCRIPT"

if grep -q 'meminfo' "$SCRIPT"; then
	fail "the client still sends [meminfo] or runs the openbsd-meminfo helper: $(grep -n 'meminfo' "$SCRIPT")"
fi

work=$(mktempdir)
SNIPPET="$work/memory-sections.sh"
STUBS="$work/bin"
mkdir -p "$STUBS"

# From [vmstat-s] up to, not including, [swapctl]; /sbin/swapctl is not run.
sed -n '/^echo "\[vmstat-s\]"/,/^echo "\[swapctl\]"/p' "$SCRIPT" | sed '$d' > "$SNIPPET"
grep -q 'echo "\[vmstat-s\]"' "$SNIPPET" || fail "could not cut the memory block out of $SCRIPT"

cat > "$STUBS/vmstat" <<'EOF'
#!/bin/sh
[ "$*" = "-s" ] || { echo "vmstat: unexpected arguments: $*" >&2; exit 1; }
printf '       4096 bytes per page\n     131072 pages free\n     262144 swap pages\n'
EOF
cat > "$STUBS/sysctl" <<'EOF'
#!/bin/sh
[ "$*" = "hw.physmem" ] || { echo "sysctl: unexpected arguments: $*" >&2; exit 1; }
echo 'hw.physmem=1073741824'
EOF
chmod +x "$STUBS/vmstat" "$STUBS/sysctl"

out=$(env PATH="$STUBS:$PATH" sh "$SNIPPET" 2>"$work/stderr.log") \
	|| fail "the memory block failed: $(cat "$work/stderr.log")"

want='[vmstat-s]
       4096 bytes per page
     131072 pages free
     262144 swap pages
[sysctl]
hw.physmem=1073741824'
assert_equal "$want" "$out" \
	"the memory block must send vmstat -s and sysctl hw.physmem as they print"

pass "xymonclient-openbsd.sh sends [vmstat-s] and [sysctl], each as its tool prints it, and no [meminfo]"
