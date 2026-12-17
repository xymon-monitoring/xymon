#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/rrd/vmstat-by-heading.sh
#
# do_vmstat.c took each vmstat.rrd dataset from a fixed column, one table per
# platform (#546). Current NetBSD and OpenBSD print no "w" column, and the
# disk columns follow the host's disks, so every column after them shifted:
# cpu_usr got the idle percentage, cpu_idl nothing, mem_free the page faults.
# FreeBSD 15 prints memory in bytes, which overflowed the int it was read into;
# OpenBSD prints it with a unit ("4860M").
#
# xymond_client now sends vmstat's heading line after the data line, and
# do_vmstat.c takes each dataset from the column of its name, memory in KB, on
# the platforms whose output this was checked against. The rows below are real
# vmstat output from NetBSD 11.1, OpenBSD 8.0, FreeBSD 15.2, Solaris 11.4 and
# Linux (procps 4.0.4).
#
# Pinned here, with do_vmstat.c built into a harness that prints what would be
# written to vmstat.rrd:
#   - NetBSD, OpenBSD, FreeBSD: each dataset from its column, memory in KB,
#     a value with a fraction and a unit ("1.5G") included
#   - Solaris and Linux: the same values as before, dataset for dataset
#   - no heading (an older xymond_client), a heading of another width, or a
#     platform this was not checked on (AIX): the fixed columns, as before

set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
# shellcheck source=tests/lib/assert.sh
. "$here/../lib/assert.sh"

require_cc

work=$(mktempdir)
harness="$work/vmstat-by-heading"
if ! asan_usable || ! "$CC" -g -O1 -fsanitize=address,undefined -o "$harness" \
		"$here/vmstat-by-heading-harness.c" 2>"$work/cc-asan.log"; then
	"$CC" -g -O1 -o "$harness" "$here/vmstat-by-heading-harness.c" 2>"$work/cc.log" \
		|| { cat "$work/cc.log" >&2; fail "harness does not compile"; }
fi

run() {	# OS DATA [HEADING]: what vmstat.rrd would get, one dataset=value a line
	if [ $# -ge 3 ]; then
		printf 'data host.vmstat\n%s\n%s\n%s\n' "$1" "$2" "$3"
	else
		printf 'data host.vmstat\n%s\n%s\n' "$1" "$2"
	fi | ASAN_OPTIONS="detect_leaks=0${ASAN_OPTIONS:+:$ASAN_OPTIONS}" "$harness" \
		|| fail "the harness failed on $1"
}
has() {	# OUTPUT CASE dataset=value...
	out=$1 case=$2; shift 2
	for want in "$@"; do
		grep -qx -- "$want" <<<"$out" || fail "$case: want $want, got: $(printf '%s' "$out" | tr '\n' ' ')"
	done
}

nb_head=' r b      avm    fre  flt  re  pi   po   fr   sr l0 d0   in   sy  cs us sy id'
nb_data=' 0 0    71612 5901624 4388  0   0    0    0    0 94 93  193 10747 468 1  2 98'
out=$(run netbsd "$nb_data" "$nb_head")
has "$out" "NetBSD 11.1" cpu_usr=1 cpu_sys=2 cpu_idl=98 cpu_w=U mem_avm=71612 mem_free=5901624 \
	cpu_int=193 cpu_syc=10747 cpu_csw=468 dsk_f0=94 dsk_m0=93 dsk_w0=U

out=$(run netbsd "$nb_data")
has "$out" "NetBSD 11.1 without a heading (an older xymond_client)" cpu_usr=98 cpu_idl=U

out=$(run netbsd "$nb_data" "${nb_head% id}")
has "$out" "NetBSD 11.1 with a heading of another width" cpu_usr=98 cpu_idl=U

ob_head=' r   s   avm     fre  flt  re  pi  po  fr  sr cd0 sd0  int   sys   cs us sy id'
ob_data=' 3  68  422M   4860M 47950   0   0   0   0   0   0 3712 3018 63975 8234  6 30 64'
out=$(run openbsd "$ob_data" "$ob_head")
has "$out" "OpenBSD 8.0" cpu_usr=6 cpu_sys=30 cpu_idl=64 cpu_b=U cpu_w=U \
	mem_avm=432128 mem_free=4976640 cpu_int=3018 cpu_syc=63975 cpu_csw=8234

# A value with a fraction and a unit, as OpenBSD can print one: read whole,
# and not through the old loop's strcpy() over itself (undefined behaviour).
out=$(run openbsd "${ob_data/4860M/1.5G}" "$ob_head")
has "$out" "OpenBSD 8.0, free memory 1.5G" mem_free=1572864

fb_head=' r  b  w  avm  fre  flt  re  pi  po   fr   sr vtb0  cd0   in   sy   cs us sy id'
fb_data=' 0  0  0 4949305114624 6061064192    2   0   0   0    0    5    0    0    2   67   91  0  0 100'
out=$(run freebsd "$fb_data" "$fb_head")
has "$out" "FreeBSD 15.2" cpu_idl=100 cpu_syc=67 cpu_csw=91 mem_avm=4833305776 mem_free=5919008 \
	dsk_da0=0 dsk_pa0=0

same() {	# CASE OS DATA HEADING: the heading changes nothing
	old=$(run "$2" "$3"); new=$(run "$2" "$3" "$4")
	[ "$old" = "$new" ] || fail "$1: the heading changed the values: $(diff <(printf '%s\n' "$old") <(printf '%s\n' "$new") | tr '\n' ' ')"
}
same "Solaris 11.4" solaris \
	' 0 0 0 6434968 4492348 12 62 0  0  0  0  0 173 0  0  0  770  204  599  0  1 99' \
	' r b w   swap  free  re  mf pi po fr de sr b0 s0 -- --   in   sy   cs us sy id'
same "Linux, procps 4.0.4" linux \
	' 0  0      0 14421588  44048 1232532    0    0     0 23520  672  610  0  0 98  2  0  0' \
	' r  b   swpd   free   buff  cache   si   so    bi    bo   in   cs us sy id wa st gu'
same "AIX, not read by heading" aix \
	' 1  1 1006403  15318   0   0   0   0    0   0  20   597  396  0  0 99  0' \
	' r  b   avm   fre  re  pi  po  fr   sr  cy  in   sy  cs us sy id wa'

pass "do_vmstat.c reads vmstat's columns by their heading on NetBSD, OpenBSD and FreeBSD, and as before elsewhere"
