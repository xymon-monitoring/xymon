#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/client/diskstats-darwin.sh
#
# Pins that xymonclient-darwin.sh sends in [diskstats] what ioreg prints, all of
# it (#1066), and that it asks for two levels of the tree: the whole of it is
# hundreds of KB on a real Mac, half of what a client report may hold.
#
# Run on that line of the script, with a stub for ioreg.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

SCRIPT="$(find_root)/client/xymonclient-darwin.sh"
[ -f "$SCRIPT" ] || skip "$SCRIPT missing"

work=$(mktempdir)
mkdir "$work/bin"
grep '^if command -v ioreg' "$SCRIPT" > "$work/block.sh" || fail "the ioreg line is gone from $SCRIPT, or changed"
cat > "$work/bin/ioreg" <<'STUB'
#!/bin/sh
echo "+-o IOBlockStorageDriver"
echo "  |   \"Statistics\" = {}"
echo "args: $*"
STUB
chmod +x "$work/bin/ioreg"

assert_equal '[diskstats]
+-o IOBlockStorageDriver
  |   "Statistics" = {}
args: -rc IOBlockStorageDriver -l -w0 -d 2' "$(PATH="$work/bin:$PATH" sh "$work/block.sh")" \
	"[diskstats] is not ioreg's output as it is, or not two levels of it"

pass "the macOS client sends ioreg's disk statistics as printed, two levels deep"
