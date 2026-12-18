#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/client/memory-darwin-sections.sh
#
# The macOS client sends vm_stat's output in a section named after the tool,
# [vm_stat] (#1066), no longer [meminfo]: on the BSDs [meminfo] is the output
# of xymon's own helpers, and the name says nothing of the tool. The server
# side is tests/server/memory-darwin-rows.sh, which reads both names.
#
# The block from [vm_stat] to [swapusage] is cut out of the script and run
# with vm_stat stubbed, so it runs on any platform.
#
# Pinned here:
#   - [vm_stat] carrying vm_stat's output as vm_stat printed it
#   - no [meminfo] section anywhere in the script

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

ROOT=$(find_root)
SCRIPT="$ROOT/client/xymonclient-darwin.sh"
[ -f "$SCRIPT" ] || fail "missing $SCRIPT"

if grep -n '\[meminfo\]' "$SCRIPT" >/dev/null; then
	fail "the client still sends [meminfo]: $(grep -n '\[meminfo\]' "$SCRIPT")"
fi

work=$(mktempdir)
SNIPPET="$work/memory-sections.sh"
STUBS="$work/bin"
mkdir -p "$STUBS"

# From [vm_stat] up to, not including, [swapusage].
sed -n '/^echo "\[vm_stat\]"/,/^echo "\[swapusage\]"/p' "$SCRIPT" | sed '$d' > "$SNIPPET"
grep 'echo "\[vm_stat\]"' "$SNIPPET" >/dev/null || fail "could not cut the [vm_stat] block out of $SCRIPT"

cat > "$STUBS/vm_stat" <<'STUB'
#!/bin/sh
[ "$#" -eq 0 ] || { echo "vm_stat: unexpected arguments: $*" >&2; exit 1; }
printf 'Mach Virtual Memory Statistics: (page size of 16384 bytes)\nPages free:                                    64000.\n'
STUB
chmod +x "$STUBS/vm_stat"

out=$(env PATH="$STUBS:$PATH" sh "$SNIPPET" 2>"$work/stderr.log") \
	|| fail "the [vm_stat] block failed: $(cat "$work/stderr.log")"

want='[vm_stat]
Mach Virtual Memory Statistics: (page size of 16384 bytes)
Pages free:                                    64000.'
assert_equal "$want" "$out" \
	"the [vm_stat] block must send vm_stat's output as it prints it"

pass "xymonclient-darwin.sh sends vm_stat in [vm_stat], as it prints it, and no [meminfo]"
