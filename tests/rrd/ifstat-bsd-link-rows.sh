#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/rrd/ifstat-bsd-link-rows.sh
#
# What xymond_rrd records from "netstat -ibn" of the BSDs and macOS. Pins, on
# the real worker and on rows those systems print:
#   - the <Link> row of an interface is recorded, with or without a hardware
#     address in it, and the rows of its addresses are not recorded as well;
#   - the loopback is not recorded, whose rows a client sends too;
#   - a "*", for an interface that is down, is not part of its name, and a "."
#     or "-" is;
#   - an interface without any traffic gets no RRD, and one that has an RRD is
#     updated when its counters are 0;
#   - a report without <Link> rows, from an older client, is recorded from the
#     address rows, into the same file.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMOND_RRD "xymond/xymond_rrd"
require_cc
require_gnu_make
ROOT=$(find_root)

work=$(mktempdir)
ts=$(date +%s)
mkdir -p "$work/tmp" "$work/home/etc" "$work/rrd"
: > "$work/home/etc/analysis.cfg"
: > "$work/hosts.cfg"

rrddef=$(xymon_makevar "$ROOT" RRDDEF)
rrdincdir=$(xymon_makevar "$ROOT" RRDINCDIR)
rrdlibs=$(xymon_makevar "$ROOT" RRDLIBS)
[ -n "$rrdlibs" ] || rrdlibs="-lrrd"
harness_ldflags=$(xymon_ldflags "$ROOT")
# shellcheck disable=SC2086  # configured flags are deliberate word-split lists
"$CC" -iquote "$ROOT/include" $rrddef $rrdincdir \
	-o "$work/rrd-lastupdate" \
	"$ROOT/tests/rrd/inode-unix-columns-harness.c" $rrdlibs $harness_ldflags \
	2>"$work/cc.log" || { cat "$work/cc.log" >&2; fail "librrd last-update harness does not compile"; }

# record HOST OS: the interface report on stdin, as HOST's, at time $ts
record() {
	{
		printf '@@data|%s|127.0.0.1|origin|%s|ifstat|%s|/\n' "$ts" "$1" "$2"
		printf 'data %s.ifstat\n%s\n' "$1" "$2"
		cat
		printf '@@\n'
	} | env XYMONHOME="$work/home" XYMONTMP="$work/tmp" XYMONRUNDIR="$work/tmp" \
		HOSTSCFG="!$work/hosts.cfg" \
		"$XYMOND_RRD" --rrddir="$work/rrd" >"$work/worker.log" 2>&1 \
		|| { cat "$work/worker.log" >&2; fail "the worker exited non-zero"; }
}
files() { (cd "$work/rrd/$1" 2>/dev/null && ls) | LC_ALL=C sort | tr '\n' ' '; }
# stored HOST INTERFACE: "sent received", in the order of the RRD's datasets
stored() {
	local u
	u=$("$work/rrd-lastupdate" "$work/rrd/$1/ifstat.$2.rrd" 2>/dev/null || true)
	awk '/^[0-9]+:/ { print $2, $3; exit }' <<<"$u"
}

# The address rows differ from the <Link> rows here, as they do not on the real
# systems, so that what is recorded tells which one was read.
for os in openbsd netbsd; do
	record "$os" "$os" <<'TXT'
Name    Mtu   Network     Address               Ibytes     Obytes
lo0     32768 <Link>                               331        331
lo0     32768 127/8       127.0.0.1                331        331
vio0    1500  <Link>      52:54:00:12:34:56    2601732     139877
vio0    1500  192.168.122 192.168.122.10             1          2
tun0    1500  <Link>                               100        200
vlan0.5 1500  <Link>      52:54:00:12:34:57        300        400
wg0*    1420  <Link>                               500        600
enc0*   0     <Link>                                 0          0
pflog0  33136 <Link>                                 0          0
TXT
	assert_equal "ifstat.tun0.rrd ifstat.vio0.rrd ifstat.vlan0.5.rrd ifstat.wg0.rrd " "$(files "$os")" \
		"$os: the interfaces recorded are not those that carried traffic"
	assert_equal "139877 2601732" "$(stored "$os" vio0)" "$os: the <Link> row is not what is recorded"
	assert_equal "200 100" "$(stored "$os" tun0)" "$os: a <Link> row without an address is read wrongly"
	assert_equal "600 500" "$(stored "$os" wg0)" "$os: an interface that is down is read wrongly"
done

record darwin darwin <<'TXT'
Name       Mtu   Network       Address            Ipkts Ierrs     Ibytes    Opkts Oerrs     Obytes  Coll
lo0        16384 <Link#1>                           331     0      79194      331     0      79194     0
lo0        16384 127           127.0.0.1            331     -      79194      331     -      79194     -
gif0*      1280  <Link#2>                             0     0          0        0     0          0     0
en0        1500  <Link#7>    ae:b5:5d:d6:71:06     2719     0    2352180     2276     0     803604     0
en0        1500  192.168.64    192.168.64.23          3     -          4        5     -          6     -
utun0      1500  <Link#8>                             7     0          8        9     0        100     0
utun0      1500  fe80::d704: fe80:8::d704:1027        0     -          0        1     -        100     -
TXT
assert_equal "ifstat.en0.rrd ifstat.utun0.rrd " "$(files darwin)" \
	"macOS: the interfaces recorded are not those that carried traffic"
assert_equal "803604 2352180" "$(stored darwin en0)" "macOS: the <Link> row is not what is recorded"
assert_equal "100 8" "$(stored darwin utun0)" "macOS: a <Link> row without an address is read wrongly"

record freebsd freebsd <<'TXT'
Name     Mtu Network           Address                           Ipkts Ierrs Idrop     Ibytes    Opkts Oerrs     Obytes  Coll
vtnet0  1500 <Link#1>          52:54:00:12:34:56                  1040     0     0    1307293      605     0      81567     0
vtnet0     - 192.168.122.0/24  192.168.122.10                         3     -     -          4        5     -          6     -
lo0    16384 <Link#5>          lo0                                   7     0     0          8        7     0          8     0
lo0        - 127.0.0.0/8       127.0.0.1                             7     -     -          8        7     -          8     -
lo1    16384 <Link#6>          lo1                                   7     0     0          8        7     0          8     0
old0    1500 192.168.5.0/24    192.168.5.1                           7     0     0          4        7     0          6     0
old0    1500 <Link#7>          52:54:00:12:34:58                     7     0     0        700        7     0        701     0
em0.100 1500 <Link#2>          52:54:00:12:34:57                    11     0     0         12       13     0         14     0
tun0*   1500 <Link#3>                                               21     0     0         22       23     0         24     0
enc0*   1536 <Link#4>          enc0                                  0     0     0          0        0     0          0     0
TXT
assert_equal "ifstat.em0.100.rrd ifstat.old0.rrd ifstat.tun0.rrd ifstat.vtnet0.rrd " "$(files freebsd)" \
	"FreeBSD: the interfaces recorded are not those that carried traffic"
assert_equal "81567 1307293" "$(stored freebsd vtnet0)" "FreeBSD: a <Link> row is read wrongly"
assert_equal "701 700" "$(stored freebsd old0)" "FreeBSD: an address row with an MTU, as older releases print it, is recorded"
assert_equal "24 22" "$(stored freebsd tun0)" "FreeBSD: a <Link> row without an address is read wrongly"

# An older client, then an updated one, then a reboot.
record older openbsd <<'TXT'
Name    Mtu   Network     Address               Ibytes     Obytes
vio0    1500  192.168.122 192.168.122.10          1000       2000
TXT
assert_equal "2000 1000" "$(stored older vio0)" "a report without <Link> rows is no longer recorded"
ts=$((ts+300))
record older openbsd <<'TXT'
Name    Mtu   Network     Address               Ibytes     Obytes
vio0    1500  <Link>      52:54:00:12:34:56       1100       2100
vio0    1500  192.168.122 192.168.122.10          1100       2100
TXT
assert_equal "ifstat.vio0.rrd " "$(files older)" "an updated client gets another file for the same interface"
assert_equal "2100 1100" "$(stored older vio0)" "an updated client does not go on in its RRD"
ts=$((ts+300))
record older openbsd <<'TXT'
Name    Mtu   Network     Address               Ibytes     Obytes
vio0    1500  <Link>      52:54:00:12:34:56          0          0
TXT
assert_equal "0 0" "$(stored older vio0)" "an interface with an RRD is not updated while its counters are 0"

pass "xymond_rrd records BSD and macOS traffic from netstat's <Link> rows, or from the address rows of an older client"
