#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/server/disk-unmeasured-severity.sh
#
# An unreachable mount reports an all-dash marker row, which xymond names "is
# unreachable (not measured)" and, by default, turns red. A DISK rule's
# UNMEASURED= qualifier softens that per mount:
#
#   UNMEASURED=red     (default) critical, raises an alert
#   UNMEASURED=yellow  warning, raises an alert
#   UNMEASURED=clear   the honest "no data" colour: the column leaves green so
#                      it stays visible, but no alert -- clear sorts below
#                      yellow, so it neither pages nor masks a real red row
#
# Three hosts carry the same marker row under three rules; each is checked for
# its disk column colour and the colour word in the alert line. Driven through
# the real xymond_client in --local --no-update mode (statuses print to stdout).
#
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMOND_CLIENT xymond/xymond_client

work=$(mktempdir)
mkdir -p "$work/home"

# One rule per host. UNMEASURED= is written last, to confirm it parses as a
# trailing qualifier and not as a positional threshold.
cat > "$work/analysis.cfg" <<'CFG'
HOST=redhost
	DISK /remote/nfs 90 95
HOST=yellowhost
	DISK /remote/nfs 90 95 UNMEASURED=yellow
HOST=clearhost
	DISK /remote/nfs 90 95 UNMEASURED=clear
CFG

report() {
	printf '%s' "@@client|1755640000|127.0.0.1|$1|linux|linux|
[df]
Filesystem 1024-blocks Used Available Capacity Mounted on
/dev/sda1 1000000 400000 600000 40% /
srv:/exp - - - - /remote/nfs
@@
" | env XYMONHOME="$work/home" XYMONTMP="$work" \
	"$XYMOND_CLIENT" --local --no-update --config="$work/analysis.cfg" \
	2>>"$work/stderr.log"
}

red=$(report redhost)
yellow=$(report yellowhost)
clear=$(report clearhost)

# Default: red, and an alert. (A host with no UNMEASURED= keeps today's behaviour.)
assert_match "redhost\.disk red" "$red" \
	"an unmeasured mount is red by default"
assert_contains "&red /remote/nfs is unreachable (not measured)" "$red" \
	"the default red marker is not named"

# UNMEASURED=yellow: the column is yellow, named yellow -- the qualifier parsed
# even though it followed the thresholds positionally.
assert_match "yellowhost\.disk yellow" "$yellow" \
	"UNMEASURED=yellow did not soften the column to yellow"
assert_contains "&yellow /remote/nfs is unreachable (not measured)" "$yellow" \
	"the yellow marker is not named, or UNMEASURED= was mis-parsed as a threshold"

# UNMEASURED=clear: the column is clear (not green, not yellow/red), named clear.
assert_match "clearhost\.disk clear" "$clear" \
	"UNMEASURED=clear did not leave the column clear"
assert_contains "&clear /remote/nfs is unreachable (not measured)" "$clear" \
	"the clear marker is not named clear"
assert_not_match "clearhost\.disk red" "$clear" \
	"UNMEASURED=clear still turned the column red"
assert_not_match "clearhost\.disk yellow" "$clear" \
	"UNMEASURED=clear still turned the column yellow"

pass "an unmeasured mount's severity follows the DISK rule's UNMEASURED= colour"
