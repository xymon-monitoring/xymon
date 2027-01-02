#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/rrd/ifstat-linux-proc-net-dev.sh
#
# The traffic of a Linux host without ifconfig comes from /proc/net/dev. Pins,
# on the real xymond_rrd, what is recorded from it:
#   - one RRD per interface, whatever of . - _ @ + is in its name, with bytes
#     received from the 1st column and bytes sent from the 9th;
#   - none for lo, for an interface without any traffic, nor for a name with
#     other characters;
#   - an interface that has an RRD is still updated when its counters are 0, as
#     after a reboot, and one that only sends is recorded;
#   - the largest counter there is, one right after the colon, as old kernels
#     print it, and a line with a column more than today's;
#   - INTERFACES: in hosts.cfg applies;
# that ifconfig's output, old and new, is recorded as before; and that a host
# going from one to the other goes on in the same file.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

require_bin XYMOND_RRD "xymond/xymond_rrd"
require_cc
require_gnu_make
ROOT=$(find_root)

work=$(mktempdir)
ts=$(date +%s)
mkdir -p "$work/tmp" "$work/home/etc"
: > "$work/home/etc/analysis.cfg"
printf '127.0.0.1 filtered # INTERFACES:^eth\n' > "$work/hosts.cfg"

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

# record HOST: the interface report on stdin, as HOST's, at time $ts
record() {
	{
		printf '@@data|%s|127.0.0.1|origin|%s|ifstat|linux|/\n' "$ts" "$1"
		printf 'data %s.ifstat\nlinux\n' "$1"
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
mkdir "$work/rrd"

record proc <<'TXT'
Inter-|   Receive                                                |  Transmit
 face |bytes    packets errs drop fifo frame compressed multicast|bytes    packets errs drop fifo colls carrier compressed
    lo: 1336416625 2074734    0    0    0     0          0         0 1336416625 2074734    0    0    0     0       0          0
  eth0: 15366343     798    0    0    0     0          0         0    43973     596    0    0    0     0       0          0
br-3f2a: 1001 2 3 4 5 6 7 8 1009 10 11 12 13 14 15 16
eth0.100:2001 2 3 4 5 6 7 8 2009 10 11 12 13 14 15 16
  sit0:       0       0    0    0    0     0          0         0        0       0    0    0    0     0       0          0
   wg0: 0 0 0 0 0 0 0 0 3009 1 0 0 0 0 0 0
 a+b@c: 4001 2 3 4 5 6 7 8 4009 10 11 12 13 14 15 16
  more: 5001 2 3 4 5 6 7 8 5009 10 11 12 13 14 15 16 17
   big: 18446744073709551615 2 3 4 5 6 7 8 6009 10 11 12 13 14 15 16
 <b>"x: 7001 2 3 4 5 6 7 8 7009 10 11 12 13 14 15 16
TXT
assert_equal "ifstat.a+b@c.rrd ifstat.big.rrd ifstat.br-3f2a.rrd ifstat.eth0.100.rrd ifstat.eth0.rrd ifstat.more.rrd ifstat.wg0.rrd " \
	"$(files proc)" "the interfaces recorded from /proc/net/dev are not those that carried traffic"
assert_equal "4009 4001" "$(stored proc a+b@c)" "an interface with + and @ in its name is recorded wrongly"
assert_equal "5009 5001" "$(stored proc more)" "a line with an extra column is recorded wrongly"
assert_equal "3009 0" "$(stored proc wg0)" "an interface that only sends is recorded wrongly"
assert_equal "43973 15366343" "$(stored proc eth0)" "eth0's bytes sent and received are not the 9th and 1st columns"
assert_equal "1009 1001" "$(stored proc br-3f2a)" "an interface with a dash in its name is recorded wrongly"
assert_equal "2009 2001" "$(stored proc eth0.100)" "a counter right after the colon is read wrongly"

record new <<'TXT'
eth0: flags=4163<UP,BROADCAST,RUNNING,MULTICAST>  mtu 1500
        inet 172.17.0.2  netmask 255.255.0.0  broadcast 172.17.255.255
        RX packets 798  bytes 15366343 (14.6 MiB)
        TX packets 596  bytes 43973 (42.9 KiB)

lo: flags=73<UP,LOOPBACK,RUNNING>  mtu 65536
        RX packets 5  bytes 77 (77.0 B)
        TX packets 5  bytes 77 (77.0 B)
TXT
assert_equal "ifstat.eth0.rrd " "$(files new)" "ifconfig's interfaces are no longer recorded as before"
assert_equal "43973 15366343" "$(stored new eth0)" "ifconfig's counters are no longer recorded as before"

record old <<'TXT'
eth0      Link encap:Ethernet  HWaddr 02:42:AC:11:00:02
          inet addr:172.17.0.2  Bcast:172.17.255.255  Mask:255.255.0.0
          RX packets:798 errors:0 dropped:0 overruns:0 frame:0
          RX bytes:15366343 (14.6 MiB)  TX bytes:43973 (42.9 KiB)
TXT
assert_equal "43973 15366343" "$(stored old eth0)" "old ifconfig's counters are no longer recorded as before"

record filtered <<'TXT'
  eth0: 1001 2 3 4 5 6 7 8 1009 10 11 12 13 14 15 16
br-3f2a: 1001 2 3 4 5 6 7 8 1009 10 11 12 13 14 15 16
TXT
assert_equal "ifstat.eth0.rrd " "$(files filtered)" "INTERFACES: is not applied to /proc/net/dev"

# Five minutes later: net-tools is gone from "new", and "proc" has rebooted.
ts=$((ts+300))
record new <<'TXT'
  eth0: 15366999     800    0    0    0     0          0         0    44000     600    0    0    0     0       0          0
TXT
assert_equal "ifstat.eth0.rrd " "$(files new)" "a host that loses ifconfig gets another file for the same interface"
assert_equal "44000 15366999" "$(stored new eth0)" "a host that loses ifconfig does not go on in its RRD"
record proc <<'TXT'
  eth0: 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0
  sit0: 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0
TXT
assert_equal "0 0" "$(stored proc eth0)" "an interface with an RRD is not updated while its counters are 0"
case " $(files proc)" in *" ifstat.sit0.rrd "*) fail "an interface without any traffic got an RRD";; esac

pass "xymond_rrd records Linux traffic from /proc/net/dev, and from ifconfig as before"
