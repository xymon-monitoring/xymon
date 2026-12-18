#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/client/memory-freebsd-sections.sh
#
# The FreeBSD client sends the memory total as sysctl prints it (#1066), in
# [sysctl], "sysctl hw.physmem"; free memory and swap were already sent as
# their tools print them, in [vmtotal] and [swapinfo]. It no longer sends
# [meminfo], the output of the freebsd-meminfo helper; the helper is gone.
# The server side is tests/analysis/memory-freebsd-native.sh.
#
# The [sysctl] block is cut out of the script and run with sysctl stubbed, so
# it runs on any platform.
#
# Pinned here:
#   - [sysctl] carrying sysctl's output as it printed it; sysctl is asked for
#     hw.physmem by name
#   - no [meminfo] section and no call to the helper anywhere in the script

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

ROOT=$(find_root)
SCRIPT="$ROOT/client/xymonclient-freebsd.sh"
[ -f "$SCRIPT" ] || fail "missing $SCRIPT"

if grep -q 'meminfo' "$SCRIPT"; then
	fail "the client still sends [meminfo] or runs the freebsd-meminfo helper: $(grep -n 'meminfo' "$SCRIPT")"
fi

work=$(mktempdir)
SNIPPET="$work/memory-sections.sh"
STUBS="$work/bin"
mkdir -p "$STUBS"

# From [sysctl] up to, not including, [swapinfo].
sed -n '/^echo "\[sysctl\]"/,/^echo "\[swapinfo\]"/p' "$SCRIPT" | sed '$d' > "$SNIPPET"
grep -q 'echo "\[sysctl\]"' "$SNIPPET" || fail "could not cut the [sysctl] block out of $SCRIPT"

cat > "$STUBS/sysctl" <<'EOF2'
#!/bin/sh
[ "$*" = "hw.physmem" ] || { echo "sysctl: unexpected arguments: $*" >&2; exit 1; }
echo 'hw.physmem: 6395994112'
EOF2
chmod +x "$STUBS/sysctl"

out=$(env PATH="$STUBS:$PATH" sh "$SNIPPET" 2>"$work/stderr.log") \
	|| fail "the [sysctl] block failed: $(cat "$work/stderr.log")"

want='[sysctl]
hw.physmem: 6395994112'
assert_equal "$want" "$out" "the client must send sysctl hw.physmem as it prints, in [sysctl]"

pass "xymonclient-freebsd.sh sends [sysctl] as sysctl prints it, and no [meminfo]"
