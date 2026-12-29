#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/rrd/iostatdisk-solaris.sh
#
# The Solaris client ships `iostat -dxsrP` in an [iostatdisk] section, which
# xymond/client/solaris.c forwards as a "data HOST.iostatdisk" message. That
# feed produced no graphs at all, for three reasons, all asserted here through
# the real xymond_rrd worker:
#
#   1. do_rrd.c had no "iostatdisk" dispatch, so the message was dropped.
#   2. do_iostatdisk_rrd() built the RRD values but never called
#      create_and_update_rrd(), so nothing was ever written.
#   3. for a normal disk the device id was left empty, so every disk would
#      have collided into one "iostat..rrd".
#
# The format has two chunks (a boot-time summary, then the 5-minute average);
# the handler must skip the first. The first chunk here carries a device
# (dad9,z) that the second lacks, so a skipped first chunk is provable from the
# files alone: iostat.dad9,z.rrd must not appear.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMOND_RRD "xymond/xymond_rrd"

work=$(mktempdir)
ts=$(date +%s)
mkdir -p "$work/tmp" "$work/rrd" "$work/home/etc"
: > "$work/home/etc/analysis.cfg"
: > "$work/hosts.cfg"

{
	printf '@@data|%s|127.0.0.1|origin|solhost|iostatdisk\n' "$ts"
	printf 'solaris\n'
	# first chunk: boot-time summary -- must be skipped
	printf 'extended device statistics\n'
	printf 'device,r/s,w/s,kr/s,kw/s,wait,actv,svc_t,%%w,%%b,\n'
	printf 'dad0,a,0.0,0.7,0.0,5.8,0.0,0.0,4.3,0,0\n'
	printf 'dad9,z,9.9,9.9,9.9,9.9,0.0,0.0,9.9,0,0\n'   # unique to the first chunk
	printf 'nfs1,0.0,0.0,0.0,0.0,0.0,0.0,0.0,0,0\n'
	# second chunk: the 5-minute average -- the one to trend
	printf 'extended device statistics\n'
	printf 'device,r/s,w/s,kr/s,kw/s,wait,actv,svc_t,%%w,%%b,\n'
	printf 'dad0,a,0.0,0.6,0.0,5.1,0.0,0.0,4.2,0,0\n'
	printf 'dad0,f,0.0,12.6,0.0,65.6,0.0,0.0,0.2,0,0\n'
	printf 'dad1,h,0.0,0.0,0.0,0.0,0.0,0.0,27.1,0,0\n'
	printf 'nfs1,0.0,0.0,0.0,0.0,0.0,0.0,0.0,0,0\n'
	printf '@@\n'
} | env XYMONHOME="$work/home" XYMONTMP="$work/tmp" XYMONRUNDIR="$work/tmp" \
	HOSTSCFG="$work/hosts.cfg" \
	"$XYMOND_RRD" --rrddir="$work/rrd" >"$work/worker.log" 2>&1 \
	|| { cat "$work/worker.log" >&2; fail "the worker exited non-zero"; }

files_of() {
	[ -d "$work/rrd/$1" ] || { cat "$work/worker.log" >&2; fail "no RRD directory was created for $1"; }
	( cd "$work/rrd/$1" && LC_ALL=C ls | LC_ALL=C sort | tr '\n' ' ' | sed 's/ $//' )
}

assert_equal "iostat.dad0,a.rrd iostat.dad0,f.rrd iostat.dad1,h.rrd iostat.nfs1.rrd" \
	"$(files_of solhost)" \
	"the iostatdisk feed did not produce one RRD per device from the second chunk"

pass "Solaris iostatdisk is dispatched, persisted, named per device, and skips the first chunk"
