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
#   - a device name wider than its column is on a line of its own, and the
#     figures follow on the next line, which starts with a blank;
#   - the command column of ps is headed "COMMAND", not "CMD".
#
# The Linux handler asked for "Capacity" and "CMD" only. A "Use%" report had
# no capacity column, so nothing in it was checked; and a wrapped row was two
# lines with too few columns each, so that filesystem was left out even where
# the header was right.
#
# Pinned here, by driving the real xymond_client in --local --no-update mode
# (statuses print to stdout instead of being sent):
#
#   - a [df] headed "Use%" is checked: a full filesystem is red;
#   - a wrapped row is checked, in [df] and in [inode], and is shown on one
#     line, which is also what the RRD handler reads the status for;
#   - a wrapped row whose second line starts with a tab is one row too;
#   - a wrapped row whose figures are "-", as for a filesystem df could not
#     read, is one row;
#   - nothing else is joined: a one-word line that the next line does not
#     continue with a blank and a figure, a row of several columns or an
#     empty line before an indented line of figures, a word standing before
#     an indented header, and an indented row whose device name starts with a
#     digit;
#   - and nothing is joined for Solaris, whose client never did: a wrapped row from a
#     Solaris host is read as it was;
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

long=/dev/mapper/a-volume-group-with-a-long-name-root
blanks='   '	# a line of blanks, kept out of the fixture's own text

out=$(printf '%s' "@@client|1755640000|127.0.0.1|plain.test|linux|linux|
[df]
Filesystem           1K-blocks      Used Available Use% Mounted on
/dev/root                 4608      2304      2304  50% /
/dev/sdb1              1000000   1000000         0 100% /full
@@
@@client|1755640000|127.0.0.1|wrap.test|linux|linux|
[df]
Filesystem           1K-blocks      Used Available Use% Mounted on
/dev/root                 4608      2304      2304  50% /
$long
                       1000000   1000000         0 100% /wrapfull
lonely
/dev/sdc1              1000000    100000    900000  10% /after
/dev/mapper/tabbed-name
	1000000    100000    900000  10% /tabbed
none
 /dev/sdd1             1000000    100000    900000  10% /indented
/dev/sde1              1000000    100000    900000  10% /before
   /dev/sdf1           1000000    100000    900000  10% /second
blank
$blanks
/dev/sdg1              1000000    100000    900000  10% /last
/dev/mapper/a-dead-one
        -         -         -  100% /dead
/dev/sdh1              1000000    100000    900000  10% /multi
   1000000   1000000         0 100% /orphan
unindented
1000000   1000000         0 100% /flush

   2000000   2000000         0 100% /afterempty
note
 10.0.0.2:/exp         1000000    100000    900000  10% /nfs2
chained
   1
   3 100% /chain
[inode]
Filesystem            Inodes   IUsed   IFree IUse% Mounted on
$long
                       65536   65536       0  100% /wrapfull
/dev/sdc1              65536    1024   64512    2% /after
@@
@@client|1755640000|127.0.0.1|sun.test|sunos|sunos|
[df]
Filesystem            kbytes    used   avail capacity  Mounted on
rpool/export/home/a-very-long-dataset-name
                     1000000 1000000       0   100%    /export/long
@@
@@client|1755640000|127.0.0.1|first.test|linux|linux|
[df]
WARNING
  Filesystem         1K-blocks      Used Available Use% Mounted on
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

# --- a wrapped row is one row ------------------------------------------------
for t in disk inode; do
	s=$(status wrap.test $t)
	assert_match "^status wrap,test\.$t red " "$s" \
		"$t: a filesystem whose row df wrapped onto two lines was not checked"
	assert_contains "/wrapfull (100% used) has reached the PANIC level" "$s" \
		"$t: the wrapped row has no PANIC line"
	grep -qE "^$long +[0-9]+ .* /wrapfull\$" <<<"$s" \
		|| fail "$t: the wrapped row is not shown on one line, as the RRD handler needs it: $(grep -nE 'wrapfull|mapper' <<<"$s" | tr '\n' '|')"
done
s=$(status wrap.test disk)
grep -qx 'lonely' <<<"$s" \
	|| fail "a one-word line that the next line does not continue was joined to it, or dropped"
grep -qE '^/dev/sdc1 .* /after$' <<<"$s" \
	|| fail "the row after a one-word line was changed"
grep -qE '^/dev/mapper/tabbed-name +[0-9]+ .* /tabbed$' <<<"$s" \
	|| fail "a wrapped row whose second line starts with a tab was not joined"
grep -qx 'none' <<<"$s" \
	|| fail "a one-word line was joined to an indented line that starts with a name, not a figure"
grep -qE '^/dev/sdd1 .* /indented$' <<<"$s" \
	|| fail "an indented row under a one-word line was changed"
grep -qE '^/dev/sde1 .* /before$' <<<"$s" \
	|| fail "a row of several columns was joined to the indented line after it"
grep -qx 'blank' <<<"$s" \
	|| fail "a one-word line was joined to a line of blanks"
grep -qE '^/dev/sdg1 .* /last$' <<<"$s" \
	|| fail "the row after a line of blanks was changed or lost"

grep -qE '^/dev/mapper/a-dead-one +- .* /dead$' <<<"$s" \
	|| fail "a wrapped row whose figures are \"-\" was not joined"
grep -qE '^/dev/sdh1 .* /multi$' <<<"$s" \
	|| fail "a row of several columns was joined to the line of figures after it"
grep -qE '^1000000 +1000000 +0 100% /orphan$' <<<"$s" \
	|| fail "an indented line of figures under a row of several columns was changed"
grep -qx 'unindented' <<<"$s" \
	|| fail "a one-word line was joined to a line of figures that does not start with a blank"
grep -qE '^2000000 +2000000 +0 100% /afterempty$' <<<"$s" \
	|| fail "an indented line of figures after an empty line was changed"
grep -qx 'chained 1' <<<"$s" \
	|| fail "after a join, what was left of the line was taken for a name and joined to the next line"
grep -qx 'note' <<<"$s" \
	|| fail "a one-word line was joined to an indented row whose device name starts with a digit"
grep -qE '^10\.0\.0\.2:/exp .* /nfs2$' <<<"$s" \
	|| fail "an indented row whose device name starts with a digit was changed"

# --- another client's report is read as it was --------------------------------
s=$(status sun.test disk)
grep -qx 'rpool/export/home/a-very-long-dataset-name' <<<"$s" \
	|| fail "a wrapped row from a Solaris client was joined: that client never did it, and its reports are read as they were ($s)"

# --- a word before an indented header is not joined to it ---------------------
s=$(status first.test disk)
assert_match "^status first,test\.disk red " "$s" \
	"a one-word line was joined to the indented header under it: the report was not read ($s)"
assert_contains "/full (100% used) has reached the PANIC level" "$s" \
	"with a one-word line before an indented header, the full filesystem has no PANIC line"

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

pass "a Linux report from plain df and ps is read: Use%, COMMAND, and a row wrapped onto two lines"
