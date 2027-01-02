#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/analysis/zos-memory-levels.sh
#
# MEMCSA, MEMECSA, MEMSQA and MEMESQA set the levels of the z/OS memory
# status, MEMPHYS, MEMSWAP and MEMACT those of the other systems. Both groups
# were stored as the same type of rule with the same numbers, so MEMPHYS was
# also taken for MEMCSA, MEMSWAP for MEMECSA and MEMACT for MEMSQA, and the
# other way round. The shipped analysis.cfg has the second group under DEFAULT,
# so a z/OS host got those levels: CSA was never reported.
#
# This drives xymond_client --local --no-update (statuses go to stdout) and
# checks the colour of the memory status:
#
#   - z/OS, with the shipped DEFAULT levels: 90 and 95 for each area;
#   - z/OS, each of the four settings: it changes its own area;
#   - Linux, with the four z/OS settings: the default levels;
#   - Linux, with MEMPHYS, MEMSWAP and MEMACT: those levels.
#
# It also checks that --dump-config prints each setting under its own name.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMOND_CLIENT xymond/xymond_client

work=$(mktempdir)
mkdir -p "$work/home"

unix_levels='	MEMPHYS 100 101
	MEMSWAP 50 80
	MEMACT 90 97'

# --dump-config takes the file named before it, so --config comes first.
run() {
	env XYMONHOME="$work/home" XYMONTMP="$work" "$XYMOND_CLIENT" \
		--config="$work/analysis.cfg" "$@" 2>"$work/stderr.log" \
		|| fail "xymond_client $* exited non-zero: $(tail -n 3 "$work/stderr.log")"
}

# zos COLOUR SETTINGS CSA ECSA SQA ESQA: the memory status of a z/OS host that
# uses these percentages of the four areas, with SETTINGS under DEFAULT.
zos() {
	local colour=$1 settings=$2 out
	printf 'DEFAULT\n%s\n' "$settings" > "$work/analysis.cfg"
	out=$(printf '@@client|1755640000|127.0.0.1|testhost|zos|zos|\n[date]\nWed Nov 25 07:00:00 UTC 2026\n[memory]\nCSA 100 %d 0\nECSA 100 %d 0\nSQA 100 %d 0\nESQA 100 %d 0\n@@\n' \
		"$3" "$4" "$5" "$6" | run --local --no-update)
	assert_contains "status testhost.memory $colour" "$out" \
		"z/OS, CSA $3 %, ECSA $4 %, SQA $5 %, ESQA $6 %, with '$settings'"
}

# linux COLOUR SETTINGS PHYS SWAP ACTUAL: the same for a Linux host.
linux() {
	local colour=$1 settings=$2 out
	printf 'DEFAULT\n%s\n' "$settings" > "$work/analysis.cfg"
	out=$(printf '@@client|1755640000|127.0.0.1|testhost|linux|linux|\n[date]\nWed Nov 25 07:00:00 UTC 2026\n[meminfo]\nMemTotal: 1024000 kB\nMemFree: %d kB\nMemAvailable: %d kB\nSwapTotal: 1024000 kB\nSwapFree: %d kB\n@@\n' \
		"$(((100 - $3) * 10240))" "$(((100 - $5) * 10240))" "$(((100 - $4) * 10240))" | run --local --no-update)
	assert_contains "status testhost.memory $colour" "$out" \
		"Linux, real $3 %, swap $4 %, actual $5 %, with '$settings'"
}

for area in "98 1 1 1" "1 98 1 1" "1 1 98 1" "1 1 1 98"; do
	# shellcheck disable=SC2086	# four numbers
	zos red "$unix_levels" $area
done
for area in "90 1 1 1" "1 90 1 1" "1 1 90 1" "1 1 1 90"; do
	# shellcheck disable=SC2086
	zos green "$unix_levels" $area
done

zos yellow "$unix_levels
	MEMCSA 20 30" 25 1 1 1
zos yellow "$unix_levels
	MEMECSA 20 30" 1 25 1 1
zos yellow "$unix_levels
	MEMSQA 20 30" 1 1 25 1
zos yellow "$unix_levels
	MEMESQA 20 30" 1 1 1 25

zos_levels='	MEMCSA 20 30
	MEMECSA 20 30
	MEMSQA 20 30
	MEMESQA 20 30'
linux green "$zos_levels" 40 40 40
linux yellow "	MEMPHYS 20 60" 40 1 1
linux yellow "	MEMSWAP 20 60" 1 40 1
linux yellow "	MEMACT 20 60" 1 1 40

printf 'DEFAULT\n%s\n%s\n' "$unix_levels" "$zos_levels" > "$work/analysis.cfg"
out=$(run --dump-config)
for setting in "MEMREAL 100 101" "MEMSWAP 50 80" "MEMACT 90 97" \
		"MEMCSA 20 30" "MEMECSA 20 30" "MEMSQA 20 30" "MEMESQA 20 30"; do
	assert_contains "$setting" "$out" "--dump-config"
done

pass "the z/OS memory levels and those of the other systems do not affect each other"
