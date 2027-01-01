#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/server/alert-mail-subject-literal.sh
#
# A mail alert's subject is built from the host and test names and handed to
# the MAIL program. The subject can hold any character a test name can -- a
# blank, a quote, a '$'. do_alert.c must pass it to the program as one
# argument, so the program receives it exactly as written; building a command
# line from it and letting a shell re-read it would act on those characters
# instead.
#
# The harness sends one red alert whose test name contains a $(...) that would
# run "touch MARKER" if a shell parsed the subject. The MAIL program is a
# recorder that saves its arguments. This pins two things: the marker is never
# created (nothing in the subject is acted on as a command), and the recorder
# holds the $(...) text verbatim (the subject arrives as one literal argument).
# It does not prove no shell process exists anywhere downstream of the mailer.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"
. "$(dirname "$0")/../lib/build-harness.sh"

ROOT=$(find_root)
here=$(dirname "$0")

CC=${CC:-cc}
command -v "$CC" >/dev/null 2>&1 || skip "no C compiler available (CC=$CC)"
require_gnu_make

[ -f "$ROOT/include/config.h" ] && [ -f "$(xymon_lib "$ROOT" libxymoncomm.a)" ] \
	|| skip "tree not built (run make first; the post-build CI suite covers this)"

work=$(mktempdir)
harness="$work/harness"

build_xymon_libs "$ROOT" "$work/libbuild.log" libxymoncomm.a

# -iquote xymond: the harness #includes do_alert.c.
HARNESS_CFLAGS="-iquote $ROOT/xymond" build_harness "$work" "$harness" \
	"$here/alert-mail-subject-literal-harness.c" libxymoncomm.a

printf '127.0.0.1  testhost  # conn\n' >"$work/hosts.cfg"
printf 'HOST=testhost\n\tMAIL nobody@example.invalid FORMAT=TEXT\n' >"$work/alerts.cfg"

# The MAIL program: record the arguments, drain the body, create nothing.
cat >"$work/recorder.sh" <<EOF
#!/bin/sh
printf '%s\n' "\$@" >"$work/args"
cat >/dev/null
EOF
chmod +x "$work/recorder.sh"

marker="$work/MARKER"
rm -f "$marker" "$work/args"

# A test name that embeds a command substitution. As one argument it is inert;
# re-read by a shell it runs "touch $marker".
testname='conn$(touch '"$marker"')'

XYMONHOME="$work" XYMONTMP="$work" MAIL="$work/recorder.sh -s" \
	"$harness" "$work/hosts.cfg" "$work/alerts.cfg" "$testname" \
	>"$work/run.out" 2>"$work/run.err" || fail "the harness did not run: $(cat "$work/run.err")"

for _ in $(seq 1 50); do [ -s "$work/args" ] && break; sleep 0.1; done
[ -s "$work/args" ] || fail "the MAIL program never ran: $(cat "$work/run.err")"

assert_file_absent() { [ ! -e "$1" ] || fail "$2"; }
assert_file_absent "$marker" "the subject was re-read by a shell: $(cat "$work/args")"

# The recorder holds the subject verbatim, so the text reached it unparsed.
assert_contains '$(touch ' "$(cat "$work/args")" "the MAIL program did not receive the subject verbatim"

pass "a mail alert's subject reaches the MAIL program as one literal argument, a metacharacter in it unacted on"
