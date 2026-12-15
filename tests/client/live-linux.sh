#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/client/live-linux.sh
#
# xymonclient-linux.sh run with this host's own df and ps. Every other client
# test puts a stub in their place, so a lane proves the script handles what the
# stub prints, and nothing about what the host's tools accept. On Alpine, whose
# df and ps are BusyBox's, the suite passed while the client sent
# "Disk collection failed: df exited 1 with no output" and an empty process
# list, with exit status 0.
#
# Pinned here, on a Linux host, with nothing stubbed:
#
#   - [df] is a df report, under a header naming the "Mounted on" column, and
#     not a collection that failed;
#   - [inode] is not a collection that failed either: nothing, or a report
#     under a header naming the free column the server reads it by -- "IFree",
#     or BusyBox df -i's "Available", which a 4.3.32 server maps (#1059);
#   - [ps] is a listing whose header names the command column "CMD", which is
#     the word the server finds it by, with at least one process under it.
#
# What the rows hold is the host's business and is not looked at: a container
# may have a single filesystem left after the client's filter, or none, which
# the client says in its own words and is not a df that failed. The host's
# XYMONCLIENT_FS_* settings are not the test's: the defaults are run.
#
# native-primitive: df, ps

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"
# shellcheck source=tests/client/fs-filter-common.sh
. "$(dirname "$0")/fs-filter-common.sh"

[ "$(uname -s)" = Linux ] || skip "the Linux client's tools are checked on a Linux host"
[ -r /proc/mounts ] || skip "/proc/mounts is not readable here: the client has no mount list to report from"

fsf_setup linux XYMONCLIENT_LINUX

fsf_extract "$TMP/df.sh"
# The [ps] block with the helper it calls, which the script defines further up.
{ sed -n '/^opt_refused()/,/^}/p' "$SCRIPT"
  sed -n '/^echo "\[ps\]"/,/^if command -v dpkg/p' "$SCRIPT" | sed '$d'; } > "$TMP/ps.sh"
grep -q 'emit_df' "$TMP/df.sh" || fail "the [df] block was not found in $SCRIPT"
grep -q 'ps ' "$TMP/ps.sh" || fail "the [ps] block was not found in $SCRIPT"

mkdir -p "$TMP/probe"
for v in $(env | sed -n 's/^\(XYMONCLIENT_FS_[A-Z_]*\)=.*/\1/p'); do unset "$v"; done
out=$(cd "$TMP" && XYMONTMP="$TMP/probe" sh "$TMP/df.sh" 2>"$TMP/df.err") || true
df=$(awk '$0 == "[inode]" { exit } NR > 1' <<<"$out")
inode=$(awk 'f; $0 == "[inode]" { f = 1 }' <<<"$out")

assert_not_contains "df exited" "$df" \
	"this host's df refused what the client asked of it ($(tr '\n' ' ' < "$TMP/df.err"))"
assert_not_contains "df exited" "$inode" \
	"this host's df refused what the client asked of it for the inode report"
[ -z "$inode" ] || case $inode in
	*"every filesystem excluded"*) ;;
	*) case $(sed -n 1p <<<"$inode") in
		*IFree*|*Available*) ;;  # GNU df -i, or BusyBox's, which a 4.3.32 server maps (#1059)
		*) fail "[inode] is not headed by a free column the server reads: $(sed -n 1,2p <<<"$inode")" ;;
	   esac ;;
esac
case $df in
	*"every filesystem excluded"*) nofs=yes ;;
	*) nofs=no
	   assert_contains "Mounted on" "$(sed -n 1p <<<"$df")" \
		"[df] does not start with a df header: $(sed -n 1,3p <<<"$df")" ;;
esac

# A container image may ship no ps at all; that is the image, not the client.
command -v ps >/dev/null 2>&1 \
	|| pass_partial "xymonclient-linux.sh reports the disks from this host's own df" "no ps on this host"

out=$(sh "$TMP/ps.sh" 2>/dev/null) || true
assert_contains "CMD" "$(sed -n 2p <<<"$out")" \
	"[ps] has no header naming the command column CMD: this host's ps gave '$(sed -n 2p <<<"$out")'"
[ "$(grep -c . <<<"$out")" -ge 3 ] \
	|| fail "[ps] lists no process under its header: $out"

[ "$nofs" = no ] \
	|| pass_partial "xymonclient-linux.sh reports the processes from this host's own ps" \
		"the client's filter leaves no filesystem on this host"
pass "xymonclient-linux.sh reports disks and processes from this host's own df and ps"
