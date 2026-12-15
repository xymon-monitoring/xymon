#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/client/inode-aix.sh
#
# xymonclient-aix.sh's [inode] section runs "df -v | df_unwrap" and sends the
# table as df prints it: it no longer reshapes the System V "df -i" layout, and
# no longer uses /usr/sysv/bin/df at all, because the server reshapes by column
# name (#1066). AIX df -v is natively tabular:
#   Filesystem 512-blocks Used Free %Used Iused Ifree %Iused Mounted on
# The client keeps only its own behaviours: drop a filesystem with no inode
# accounting (Iused "-", field 6), hold the header until a row survives, and
# rejoin a device name df wrapped onto its own line (df_unwrap). This stubs df
# and checks those.
#
# The df -v layout is from the IBM AIX df command reference, not a capture: AIX
# runs on POWER and is not emulable in CI, so its samples are added out of band.
# Real df -v output -- exact header capitalisation, column order, spacing --
# still needs verifying on an AIX host.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

ROOT=$(find_root)
SCRIPT="$ROOT/client/xymonclient-aix.sh"
[ -f "$SCRIPT" ] || fail "$SCRIPT is missing -- was the client renamed?"

work=$(mktempdir)
STUB="$work/bin"
mkdir -p "$STUB"

# The [inode] section needs df_unwrap, defined earlier as a shared block; take
# both so the extracted snippet runs on its own.
{
	sed -n '/BEGIN SHARED df_unwrap/,/END SHARED df_unwrap/p' "$SCRIPT"
	sed -n '/^echo "\[inode\]"/,/^echo "\[mount\]"/p' "$SCRIPT" | sed '$d'
} > "$work/inode.sh"

# df -v stub: /proc has no inode accounting ("-"); the last device name is long
# enough that df wrapped it onto its own line, so df_unwrap must rejoin it.
cat > "$STUB/df" <<'EOF'
#!/bin/sh
case " $* " in
	*" -v "*)
		cat <<'TABLE'
Filesystem    512-blocks      Used      Free %Used    Iused    Ifree %Iused Mounted on
/dev/hd4         5898240   3794056   2104184   65%    16390   245754     7% /
/dev/hd2         7602176   5903480   1698696   78%    56001   187477    23% /usr
/proc                  -         -         -    -          -        -     - /proc
/dev/vg00/a-very-long-logical-volume-name
                 3014656    823680   2190976   28%    10987   208753     5% /var
TABLE
		;;
	*) echo "df: unexpected args: $*" >&2; exit 2 ;;
esac
EOF
chmod +x "$STUB/df"

out=$(PATH="$STUB:$PATH" env DFLOCALONLY=yes /bin/sh "$work/inode.sh")

# "%Iused Mounted on" is the df -v native tail (the old reshape had "Mount Dir"
# and an "itotal" column, not this), so these prove the table is unreshaped.
assert_contains "%Iused Mounted on" "$out" \
	"the client must send AIX's native df -v inode header, not a reshaped layout"
assert_not_contains "itotal" "$out" \
	"the client must not compute itotal -- the server does that now"
assert_not_contains "Mount Dir" "$out" \
	"the System V df layout (Mount Dir first) must be gone"
assert_contains "/dev/hd4" "$out" \
	"a filesystem with real inode accounting must be reported"
assert_not_contains "/proc" "$out" \
	"a filesystem with no inode accounting (Iused \"-\") must be dropped"
# df_unwrap rejoined the wrapped row: its inode counts sit on the line with /var.
line=$(printf '%s\n' "$out" | grep ' /var$' || true)
assert_contains "208753" "$line" \
	"df_unwrap must rejoin the device name df wrapped, so /var's inode counts stay on its row"

# All-no-inode host: every row is "-". The section must be empty (header held),
# never a bare header the server would read as a report of no filesystems.
cat > "$STUB/df" <<'EOF'
#!/bin/sh
cat <<'TABLE'
Filesystem    512-blocks      Used      Free %Used    Iused    Ifree %Iused Mounted on
/proc                  -         -         -    -          -        -     - /proc
TABLE
EOF
chmod +x "$STUB/df"
empty=$(PATH="$STUB:$PATH" env DFLOCALONLY=yes /bin/sh "$work/inode.sh")
assert_equal "[inode]" "$empty" \
	"a host whose every filesystem lacks inode accounting yields an [inode] header and nothing else"

pass "xymonclient-aix.sh sends df -v unreshaped, dropping no-inode rows, holding the header, and rejoining wrapped rows"
