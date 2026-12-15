#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/client/inode-sunos.sh
#
# xymonclient-sunos.sh's [inode] section sends df -i as it prints: it no longer
# reshapes, because the server reshapes by column name (#1066). Solaris df -o i
# and /usr/ucb/df -i both name their columns "Filesystem iused ifree %iused
# Mounted on", which is what the solaris handler reads. This replays a realistic
# df -o i from a stub and checks the client passes the table through unchanged,
# and that an all-ZFS host (empty df -o i) yields an empty section, not a stray
# header row.
#
# The df layout is confirmed against a real Solaris 11.4 df -o i capture (a UFS
# filesystem built on a lofi device in CI): it prints "Filesystem iused ifree
# %iused Mounted on". /usr/ucb/df is not installed on Solaris 11.4, so the
# client's df -o i branch is the real path -- and the one exercised here (the
# /usr/ucb/df -i branch needs an executable at that absolute path).

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

ROOT=$(find_root)
SCRIPT="$ROOT/client/xymonclient-sunos.sh"
[ -f "$SCRIPT" ] || fail "$SCRIPT is missing -- was the client renamed?"

work=$(mktempdir)
STUB="$work/bin"
mkdir -p "$STUB"

# The [inode] section on its own: echo "[inode]" up to (not including) [mount].
sed -n '/^echo "\[inode\]"/,/^echo "\[mount\]"/p' "$SCRIPT" | sed '$d' > "$work/inode.sh"

# A df stub answering "-o i" with a realistic Solaris inode table.
cat > "$STUB/df" <<'EOF'
#!/bin/sh
case "$*" in
	"-o i")
		cat <<'TABLE'
Filesystem             iused   ifree %iused Mounted on
/dev/dsk/c16t6d0s0     199587 1664093    11% /
/dev/dsk/c3t0d0s3       75306  897302     8% /var
TABLE
		;;
	*) echo "df: unexpected args: $*" >&2; exit 2 ;;
esac
EOF
chmod +x "$STUB/df"

out=$(PATH="$STUB:$PATH" /bin/sh "$work/inode.sh")

# "%iused Mounted on" is the raw df tail; the old reshape dropped "on" and
# inserted an "itotal" column, so these two together prove the table is passed
# through unreshaped.
assert_contains "%iused Mounted on" "$out" \
	"the client must send Solaris' native inode header, keeping df's trailing 'on'"
assert_not_contains "itotal" "$out" \
	"the client must not compute itotal -- the server does that now"
assert_contains "/dev/dsk/c16t6d0s0" "$out" \
	"a UFS filesystem's inode row must be passed through"

# All-ZFS host: df -o i prints nothing. The section is its header and nothing
# more -- never a stray row the server would reject.
cat > "$STUB/df" <<'EOF'
#!/bin/sh
exit 0
EOF
chmod +x "$STUB/df"
empty=$(PATH="$STUB:$PATH" /bin/sh "$work/inode.sh")
assert_equal "[inode]" "$empty" \
	"an all-ZFS host (empty df -o i) must yield an [inode] header and nothing else"

pass "xymonclient-sunos.sh sends df -o i unreshaped, and an all-ZFS host yields an empty [inode]"
