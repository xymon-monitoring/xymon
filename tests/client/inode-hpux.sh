#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/client/inode-hpux.sh
#
# xymonclient-hp-ux.sh's [inode] section runs "bdf -il": it sends the
# Berkeley df's tabular inode report as bdf prints it and no longer reconstructs
# the SysV "df -il" multi-line format, because the server reshapes by column name
# (#1066). HP-UX bdf -il prints
#   Filesystem kbytes used avail %used iused ifree %iuse Mounted on
# This stubs bdf with a realistic table -- including a device name bdf wrapped to
# its own line -- and checks that the client sends it as it is, and [df], from
# "df -Pk", likewise. The server joins the split row.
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

sed -n '/^echo "\[df\]"/,/^echo "\[mount\]"/p' "$SCRIPT" | sed '$d' > "$work/inode.sh"

# A bdf -il stub. The second filesystem's device name is long enough that bdf
# wraps it onto its own line (its stats follow on the next).
cat > "$STUB/bdf" <<'EOF'
#!/bin/sh
cat <<'TABLE'
Filesystem          kbytes    used   avail %used iused ifree %iuse Mounted on
/dev/vg00/lvol3    1024000  500000  524000   49%  2048 30720    6% /
/dev/vg00/lvol-with-a-very-long-name
                   8388608 7302912 1077272   87% 994077 33923   97% /sapmnt/LDS
TABLE
EOF
sed 's/kbytes    used   avail %used iused ifree %iuse/1024-blocks  Used  Available Capacity/' "$STUB/bdf" > "$STUB/df"
chmod +x "$STUB/bdf" "$STUB/df"

out=$(PATH="$STUB:$PATH" /bin/sh "$work/inode.sh")

assert_equal "[df]
$("$STUB/df")
[inode]
$("$STUB/bdf")" "$out" "[df] and [inode] are not what df -Pk and bdf -il printed"

pass "xymonclient-hp-ux.sh sends df -Pk and bdf -il as they print"
