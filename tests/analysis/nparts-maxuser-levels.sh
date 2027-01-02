#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/analysis/nparts-maxuser-levels.sh
#
# NPARTS sets the levels of the nparts status (VSE), MAXUSER those of the
# maxuser status (z/OS). One function looks up both, and it did not know which
# of the two was asked for: with both settings on a host, the kind that came
# last in analysis.cfg gave the levels, and with only the other kind there,
# that one did, instead of the default (101 101: always green).
#
# This drives xymond_client --local --no-update (statuses go to stdout) with
# half of the partitions, or of the address spaces, in use, and checks the
# colour of each status:
#
#   - both settings, in either order: each status follows its own;
#   - only the other status' setting: green, the default;
#   - two settings of the right kind: the first one is used.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMOND_CLIENT xymond/xymond_client

work=$(mktempdir)
mkdir -p "$work/home"

nparts_data='[nparts]
100 50'
maxuser_data='[maxuser]
Maxusers: 100 Free: 50
RSVTSTRT: 10 Free: 10
RSVNONR: 10 Free: 10'

# check COLUMN COLOUR WHAT SETTINGS: with SETTINGS under DEFAULT, the status
# COLUMN of a host that is half full has the colour COLOUR.
check() {
	local column=$1 colour=$2 what=$3 ostype data out
	printf 'DEFAULT\n%s\n' "$4" > "$work/analysis.cfg"
	case "$column" in
	  nparts)  ostype=zvse; data=$nparts_data ;;
	  maxuser) ostype=zos;  data=$maxuser_data ;;
	esac
	out=$(printf '@@client|1755640000|127.0.0.1|testhost|%s|%s|\n[date]\nWed Nov 25 07:00:00 UTC 2026\n%s\n@@\n' \
		"$ostype" "$ostype" "$data" | env \
		XYMONHOME="$work/home" \
		XYMONTMP="$work" \
		"$XYMOND_CLIENT" --local --no-update --config="$work/analysis.cfg" \
		2>"$work/stderr.log") \
		|| fail "$what: xymond_client exited non-zero: $(tail -n 3 "$work/stderr.log")"
	assert_contains "status testhost.$column $colour" "$out" "$column, $what"
}

check nparts green "NPARTS above the use, then MAXUSER below it" \
	"	NPARTS 80 90
	MAXUSER 20 30"
check nparts red "MAXUSER above the use, then NPARTS below it" \
	"	MAXUSER 80 90
	NPARTS 20 30"
check nparts yellow "NPARTS between its levels, then MAXUSER below the use" \
	"	NPARTS 40 60
	MAXUSER 20 30"
check nparts green "only a MAXUSER setting" "	MAXUSER 20 30"
check nparts green "two NPARTS settings" \
	"	NPARTS 80 90
	NPARTS 20 30"

check maxuser green "MAXUSER above the use, then NPARTS below it" \
	"	MAXUSER 80 90
	NPARTS 20 30"
check maxuser red "NPARTS above the use, then MAXUSER below it" \
	"	NPARTS 80 90
	MAXUSER 20 30"
check maxuser yellow "MAXUSER between its levels, then NPARTS below the use" \
	"	MAXUSER 40 60
	NPARTS 20 30"
check maxuser green "only an NPARTS setting" "	NPARTS 20 30"
check maxuser green "two MAXUSER settings" \
	"	MAXUSER 80 90
	MAXUSER 20 30"

pass "nparts follows NPARTS only, and maxuser MAXUSER only"
