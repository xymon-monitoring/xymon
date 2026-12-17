#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/client/memory-freebsd-sections.sh
#
# The FreeBSD client sends the memory total in [sysctl], the output of
# "sysctl hw.physmem" (#1066), after [meminfo], the output of the
# freebsd-meminfo helper, kept for servers that read only that. The server
# side is tests/analysis/memory-freebsd-native.sh.
#
# The block from [meminfo] to [swapinfo] is cut out of the script and run with
# the helper and sysctl stubbed, so it runs on any platform.
#
# Pinned here:
#   - [meminfo], then [sysctl] carrying sysctl's output as it printed it
#   - sysctl is asked for hw.physmem by name

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

ROOT=$(find_root)
SCRIPT="$ROOT/client/xymonclient-freebsd.sh"
[ -f "$SCRIPT" ] || fail "missing $SCRIPT"

work=$(mktempdir)
SNIPPET="$work/memory-sections.sh"
STUBS="$work/bin"
mkdir -p "$STUBS" "$work/home/bin"

# From [meminfo] up to, not including, [swapinfo].
sed -n '/^echo "\[meminfo\]"/,/^echo "\[swapinfo\]"/p' "$SCRIPT" | sed '$d' > "$SNIPPET"
grep -q 'echo "\[meminfo\]"' "$SNIPPET" || fail "could not cut the memory block out of $SCRIPT"

cat > "$work/home/bin/freebsd-meminfo" <<'EOF'
#!/bin/sh
printf 'Total:6099\nFree:5712\n'
EOF
cat > "$STUBS/sysctl" <<'EOF'
#!/bin/sh
[ "$*" = "hw.physmem" ] || { echo "sysctl: unexpected arguments: $*" >&2; exit 1; }
echo 'hw.physmem: 6395994112'
EOF
chmod +x "$work/home/bin/freebsd-meminfo" "$STUBS/sysctl"

out=$(env PATH="$STUBS:$PATH" XYMONHOME="$work/home" sh "$SNIPPET" 2>"$work/stderr.log") \
	|| fail "the memory block failed: $(cat "$work/stderr.log")"

want='[meminfo]
Total:6099
Free:5712
[sysctl]
hw.physmem: 6395994112'
assert_equal "$want" "$out" \
	"the memory block must send [meminfo], then sysctl hw.physmem as it prints"

pass "xymonclient-freebsd.sh sends [meminfo] and [sysctl], sysctl's output as it prints it"
