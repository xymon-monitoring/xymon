#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/client/inode-aix.sh
#
# xymonclient-aix.sh's [inode] section runs "df -v" and sends the
# table as df prints it: it no longer reshapes the System V "df -i" layout, and
# no longer uses /usr/sysv/bin/df at all, because the server reshapes by column
# name (#1066). AIX df -v is natively tabular:
#   Filesystem 512-blocks Used Free %Used Iused Ifree %Iused Mounted on
# The server also leaves out a filesystem with no inode accounting, and joins a
# device name df printed on a line of its own with its figures. This stubs df and
# checks that the client does none of that.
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

sed -n '/^echo "\[inode\]"/,/^echo "\[mount\]"/p' "$SCRIPT" | sed '$d' > "$work/inode.sh"

# df -v stub: /proc has no inode accounting ("-"); the last device name is long
# enough that df wrapped it onto its own line.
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

assert_equal "[inode]
$("$STUB/df" -v)" "$out" "[inode] is not what df -v printed"

# A df that dies without a word is told from one with nothing to report.
printf '#!/bin/sh\nexit 3\n' > "$STUB/df"
out=$(PATH="$STUB:$PATH" env DFLOCALONLY=yes /bin/sh "$work/inode.sh" 2>/dev/null)
assert_contains "Inode report collection failed: df exited 3 with no output" "$out" \
	"a df -v that failed must be reported, not sent as an empty section"

pass "xymonclient-aix.sh sends df -v as it prints, and says when it failed"
