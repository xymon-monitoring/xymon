#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/client/inode-hpux.sh
#
# xymonclient-hp-ux.sh's [inode] section runs "bdf -il | df_unwrap": it sends the
# Berkeley df's tabular inode report as bdf prints it and no longer reconstructs
# the SysV "df -il" multi-line format, because the server reshapes by column name
# (#1066). HP-UX bdf -il prints
#   Filesystem kbytes used avail %used iused ifree %iuse Mounted on
# This stubs bdf with a realistic table -- including a device name bdf wrapped to
# its own line -- and checks the client passes the columns through, df_unwrap
# having rejoined the split row.
#
# The bdf layout is from the HP-UX bdf(1M) man page / 11i handbook, not a capture:
# HP-UX runs on PA-RISC/Itanium and is not emulable in CI, so its samples are
# added out of band. Real bdf -il output still needs verifying on an HP-UX host.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

ROOT=$(find_root)
SCRIPT="$ROOT/client/xymonclient-hp-ux.sh"
[ -f "$SCRIPT" ] || fail "$SCRIPT is missing -- was the client renamed?"

work=$(mktempdir)
STUB="$work/bin"
mkdir -p "$STUB"

# The [inode] section needs df_unwrap, defined earlier in the client as a shared
# block; take both, in order, so the extracted snippet runs on its own.
{
	sed -n '/BEGIN SHARED df_unwrap/,/END SHARED df_unwrap/p' "$SCRIPT"
	sed -n '/^echo "\[inode\]"/,/^echo "\[mount\]"/p' "$SCRIPT" | sed '$d'
} > "$work/inode.sh"

# A bdf -il stub. The second filesystem's device name is long enough that bdf
# wraps it onto its own line (its stats follow on the next) -- df_unwrap must
# rejoin it.
cat > "$STUB/bdf" <<'EOF'
#!/bin/sh
cat <<'TABLE'
Filesystem          kbytes    used   avail %used iused ifree %iuse Mounted on
/dev/vg00/lvol3    1024000  500000  524000   49%  2048 30720    6% /
/dev/vg00/lvol-with-a-very-long-name
                   8388608 7302912 1077272   87% 994077 33923   97% /sapmnt/LDS
TABLE
EOF
chmod +x "$STUB/bdf"

out=$(PATH="$STUB:$PATH" /bin/sh "$work/inode.sh")

assert_contains "%iuse" "$out" \
	"the client must send HP-UX's native bdf inode column %iuse, not a reconstructed iused%/itotal layout"
assert_not_contains "itotal" "$out" \
	"the client must not compute itotal -- the server does that now"
# df_unwrap rejoined the wrapped row: the long device name and its stats are one
# line now, so the inode figures sit on the row with the mount point.
line=$(printf '%s\n' "$out" | grep 'sapmnt/LDS')
assert_contains "994077 33923" "$line" \
	"df_unwrap must rejoin the device name bdf wrapped, so its inode counts stay on the row"

pass "xymonclient-hp-ux.sh sends bdf -il unreshaped, df_unwrap rejoining a wrapped device row"
