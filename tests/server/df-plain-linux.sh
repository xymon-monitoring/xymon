#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/server/df-plain-linux.sh
#
# The shipped Linux client sends "df -P" and a "ps -o ... cmd" of its own. A
# client that calls plain df and ps where they are BusyBox's, as on OpenWrt,
# sends what they print by themselves:
#
#   - the capacity column is headed "Use%", where -P says "Capacity";
#   - the command column of ps is headed "COMMAND", not "CMD".
#
# The Linux handler asked for "Capacity" and "CMD" only. A "Use%" report had
# no capacity column, so nothing in it was checked, and a "COMMAND" list had
# no command column, so no PROC rule found its process.
#
# Pinned here, by driving the real xymond_client in --local --no-update mode
# (statuses print to stdout instead of being sent):
#
#   - a [df] headed "Use%" is checked: a full filesystem is red;
#   - a [ps] headed "COMMAND" is searched: a PROC rule finds its process, at
#     the column the heading starts at;
#   - a [ps] with both headings is read by "CMD", as it was;
#   - a [ps] with neither says which two it looked for;
#   - an [inode] as BusyBox df -i heads it, "Inodes ... Available Use%", is
#     checked, also where df said something before the header;
#   - an [inode] headed "Use%" without an "Inodes" column is still refused: it
#     is a block report in the wrong section.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMOND_CLIENT xymond/xymond_client

work=$(mktempdir)
mkdir -p "$work/home"
cat > "$work/analysis.cfg" <<'CFG'
HOST=ps.test
	PROC "%^crond" 1
HOST=both.test
	PROC "%^/usr/sbin/crond" 1
HOST=nohdr.test
	PROC crond 1
CFG

# status HOST TEST: the one status HOST got for TEST, cut out of $out.
status()
{
	printf '%s\n' "$out" | awk -v want="status $(printf '%s' "$1" | tr . ,).$2 " '
		{ sub(/^[ \t]+/, "") }
		/^status/ { p = (index($0, want) == 1) }
		p'
}

out=$(printf '%s' "@@client|1755640000|127.0.0.1|plain.test|linux|linux|
[df]
Filesystem           1K-blocks      Used Available Use% Mounted on
/dev/root                 4608      2304      2304  50% /
/dev/sdb1              1000000   1000000         0 100% /full
@@
@@client|1755640000|127.0.0.1|ps.test|linux|linux|
[ps]
  PID USER       VSZ STAT COMMAND
    1 root      1700 S    /sbin/procd
    7 root      1100 S    CMD-daemon
  812 root      1100 S    crond -f -c /etc/crontabs -l 5
@@
@@client|1755640000|127.0.0.1|both.test|linux|linux|
[ps]
  PID COMMAND         CMD
  812 crond           /usr/sbin/crond -f
@@
@@client|1755640000|127.0.0.1|nohdr.test|linux|linux|
[ps]
  PID ARGS
  812 crond -f
@@
@@client|1755640000|127.0.0.1|bbinode.test|linux|linux|
[inode]
Filesystem              Inodes      Used Available Use% Mounted on
/dev/sdb1                65536     65536         0 100% /full
/dev/sdc1                65536      1024     64512   2% /ok
@@
@@client|1755640000|127.0.0.1|bbwarn.test|linux|linux|
[inode]
df: /mnt/x: Permission denied
Filesystem              Inodes      Used Available Use% Mounted on
/dev/sdb1                65536     65536         0 100% /full
@@
@@client|1755640000|127.0.0.1|lower.test|linux|linux|
[inode]
Filesystem Inodes iused ifree iuse% Mounted on
/dev/sdb1 100 100 0 100% /full
@@
@@client|1755640000|127.0.0.1|myinodes.test|linux|linux|
[inode]
Filesystem            MyInodes      Used Available Use% Mounted on
/dev/sdb1                65536     65536         0 100% /full
@@
@@client|1755640000|127.0.0.1|iuse.test|linux|linux|
[inode]
Filesystem           1K-blocks      Used Available Use% Mounted on
/dev/sdb1              1000000   1000000         0 100% /full
@@
" | env \
	XYMONHOME="$work/home" \
	XYMONTMP="$work" \
	"$XYMOND_CLIENT" --local --no-update --config="$work/analysis.cfg" \
	2>"$work/stderr.log") || fail "xymond_client exited non-zero: $(cat "$work/stderr.log")"

# --- "Use%" is the capacity column -------------------------------------------
s=$(status plain.test disk)
assert_match "^status plain,test\.disk red " "$s" \
	"a [df] headed Use% was not checked: its full filesystem did not turn the status red"
assert_contains "/full (100% used) has reached the PANIC level" "$s" \
	"a [df] headed Use%: the full filesystem has no PANIC line"
assert_not_contains "not found in df output" "$s" \
	"a [df] headed Use% is still reported as having no capacity column"

# --- "COMMAND" is the command column -----------------------------------------
s=$(status ps.test procs)
assert_match "^status ps,test\.procs green " "$s" \
	"a [ps] headed COMMAND was not searched: the PROC rule did not find its process"
assert_contains "crond (found 1, req. 1 or more)" "$s" \
	"a [ps] headed COMMAND: the process the rule names was not counted"
assert_not_contains "not found in ps output header" "$s" \
	"a [ps] headed COMMAND is still reported as having no command column"

# --- with both headings, "CMD" is the column, as before -----------------------
s=$(status both.test procs)
assert_contains "(found 1, req. 1 or more)" "$s" \
	"a [ps] headed both COMMAND and CMD was read by COMMAND: the rule anchored on the CMD column found nothing ($s)"

# --- with neither, the status names both --------------------------------------
s=$(status nohdr.test procs)
assert_contains "Expected string CMD or COMMAND not found in ps output header" "$s" \
	"a [ps] with neither heading does not say which two were looked for"

# --- BusyBox df -i is an inode report -----------------------------------------
s=$(status bbinode.test inode)
assert_match "^status bbinode,test\.inode red " "$s" \
	"an [inode] as BusyBox df -i heads it was not checked: $s"
assert_contains "/full (100% used) has reached the PANIC level" "$s" \
	"an [inode] as BusyBox df -i heads it: the filesystem out of inodes has no PANIC line"

# --- the header is where the columns are, not always the first line -----------
s=$(status bbwarn.test inode)
assert_match "^status bbwarn,test\.inode red " "$s" \
	"a BusyBox inode report with a line before its header was not checked: $s"

# --- GNU's names in another case are GNU's names, as the columns are read ------
s=$(status lower.test inode)
assert_match "^status lower,test\.inode red " "$s" \
	"a GNU inode header in lower case was taken for BusyBox's: $s"

# --- "Inodes" is a column name, not part of one -------------------------------
s=$(status myinodes.test inode)
assert_contains "Expected string (IUse%) not found in df output" "$s" \
	"a header with \"Inodes\" inside another column's name was taken for BusyBox's inode report: $s"

# --- a block report in [inode] is not one --------------------------------------
s=$(status iuse.test inode)
assert_match "^status iuse,test\.inode yellow " "$s" \
	"an [inode] headed Use% with no Inodes column was taken for an inode report"
assert_contains "Expected string (IUse%) not found in df output" "$s" \
	"an [inode] headed Use% with no Inodes column: the status does not name the column it needs"

pass "a Linux report from plain df and ps is read: Use% and COMMAND"
