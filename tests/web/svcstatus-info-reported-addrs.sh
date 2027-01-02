#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/web/svcstatus-info-reported-addrs.sh
#
# The host info page (SERVICE=info) shows the addresses the client reported, on
# separate "Reported IPv4:" and "Reported IPv6:" rows just above the configured
# "IP:" row (a family with none is omitted). The addresses are the client's own
# report (from [hostname-I]/[ipaddr] when sent, otherwise [ifconfig]); loopback,
# link-local, unspecified and multicast are excluded, and addresses are deduped
# numerically.
#
# With a real xymond behind svcstatus.cgi, checked:
#   - dual-stack (one NIC, v4 + global v6) beside loopback/link-local -> a
#     "Reported IPv4:" and a "Reported IPv6:" row, only the globals shown;
#   - two IPv4 in old net-tools "addr:" form, with a 0.0.0.0 down interface ->
#     both on the IPv4 row, no IPv6 row, 0.0.0.0 neither counted nor shown;
#   - a [hostname-I] list with a duplicate spelling and excluded addresses ->
#     one distinct routable per family, shown canonicalized;
#   - an unparseable [ifconfig] (netstat -in columns) -> no reported rows.
#
# It also shows:
#   - "Connected from:" the observed source of the client data (the client
#     column's sender), tagged with its address family -- the stack used;
#   - "Single-homed:" True / False / unknown -- whether the host reports exactly
#     one address in the family it connected over (the used stack);
#   - "Probe stack:" IPv4 / IPv6 / both -- config, NOT client-reported: the
#     families among the hosts.cfg IP plus the conn= addresses (what xymonnet
#     probes), so it is checked separately by varying hosts.cfg.
# Checked: dual-stack over IPv4 -> Connected from ... (IPv4), Single-homed True;
# two IPv4 -> Single-homed False; an unparseable [ifconfig] -> no reported rows
# but Single-homed unknown (we saw the IPv4 connection but no addresses); and
# Probe stack IPv4 with no conn=, both once an IPv6 conn= is added.
#
# Fail-without: removing any of these render blocks in generate_info, or
# neutralising reported_addrs, drops the row(s) and the verdict, so these
# assertions fail.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"
# shellcheck source=tests/lib/xymond-daemon.sh
. "$(dirname "$0")/../lib/xymond-daemon.sh"

ROOT=$(find_root)
require_c_buildenv "$ROOT"
require_bin XYMOND xymond/xymond
require_bin XYMONCLIENT common/xymon
require_shm_segments "$(grep -c 'setup_channel(C_[A-Z_]*, CHAN_MASTER)' "$ROOT/xymond/xymond.c")"
# shellcheck source=tests/lib/svcstatus-cgi.sh
. "$(dirname "$0")/../lib/svcstatus-cgi.sh"

svcstatus_setup --no-daemon
svcstatus_build || { cat "$work/cc.log" >&2; fail "svcstatus does not build"; }

P=$(free_port)
echo "XYMONDPORT=\"$P\"" >>"$work/etc/xymonserver.cfg"

# Give realhost a non-loopback configured IP: svcstatus_setup uses 127.0.0.1,
# which would collide with the loopback-exclusion assertion below (that IP then
# appears in the configured "IP:" row regardless of the reported row).
printf '10.9.9.9 realhost # \n' >"$work/etc/hosts.cfg"

require_cfg XYMONSERVER_CFG xymond/etcfiles/xymonserver.cfg
sed -e 's|^XYMONHOME=.*|XYMONHOME="'"$work"'/home"|' \
    -e 's|^XYMONTMP=.*|XYMONTMP="'"$work"'/home/tmp"|' \
	"$XYMONSERVER_CFG" > "$work/xymond.cfg"
mkdir -p "$work/home/etc" "$work/home/tmp" "$work/home/www"

MLPID=
"$XYMOND" --no-daemon --listen="127.0.0.1:$P" \
	--hosts="$work/etc/hosts.cfg" --env="$work/xymond.cfg" \
	--pidfile="$work/xymond.pid" --checkpoint-file="$work/chk.out" \
	> "$work/xymond.log" 2>&1 &
MLPID=$!
stop() { [ -n "$MLPID" ] || return 0; kill "$MLPID" 2>/dev/null || true; wait "$MLPID" 2>/dev/null || true; MLPID=; }
register_cleanup 'stop'
for _ in $(seq 1 100); do
	grep -q 'Setup complete' "$work/xymond.log" 2>/dev/null && break
	kill -0 "$MLPID" 2>/dev/null || fail "xymond did not start: $(cat "$work/xymond.log")"
	sleep 0.1
done
grep -q 'Setup complete' "$work/xymond.log" || fail "xymond did not start: $(cat "$work/xymond.log")"

x() { XYMON_TIMEOUT=5 "$XYMONCLIENT" "127.0.0.1:$P" "$1"; }
info() { render_live "HOST=realhost&SERVICE=info"; }

# fetch_status() reads the client flag off a status column, skipping the
# info/trends/clientlog meta-columns; a raw client message alone creates only
# those. A real client host always has ordinary columns, so give realhost one
# (cpu), or the info page never fetches the client data the addresses row needs.
x "status realhost.cpu green cpu ok" >/dev/null
sleep 0.3

# --- dual-stack (one NIC, one IPv4 + one global IPv6) beside loopback and
#     link-local: per-family 1 and 1; only the globals shown ---
x "client realhost.linux linux
[date]
Sun Nov  8 10:00:00 UTC 2026
[ifconfig]
eth0: flags=4163<UP,BROADCAST,RUNNING,MULTICAST>  mtu 1500
        inet 10.1.2.3  netmask 255.255.255.0  broadcast 10.1.2.255
        inet6 2001:db8::1  prefixlen 64  scopeid 0x0<global>
        inet6 fe80::1  prefixlen 64  scopeid 0x20<link>
lo: flags=73<UP,LOOPBACK,RUNNING>  mtu 65536
        inet 127.0.0.2  netmask 255.0.0.0
        inet6 ::1  prefixlen 128" >/dev/null
sleep 0.5
info
assert_contains "Reported IPv4:" "$OUT" "the info page has no Reported IPv4 row"
assert_contains "Reported IPv6:" "$OUT" "the info page has no Reported IPv6 row"
assert_contains "10.1.2.3" "$OUT" "the reported IPv4 address is not shown"
assert_contains "2001:db8::1" "$OUT" "the reported global IPv6 address is not shown"
assert_not_contains "127.0.0.2" "$OUT" "the IPv4 loopback was counted/shown"
assert_not_contains "fe80::1" "$OUT" "the IPv6 link-local was counted/shown"
# the client connected over loopback IPv4, so the observed-source row shows it
assert_contains "Connected from:" "$OUT" "the observed-source row is missing"
assert_contains "(IPv4)" "$OUT" "the observed source is not tagged with its family"
assert_contains "Single-homed:</th><td align=left>True" "$OUT" "one IPv4 address on the used (IPv4) stack is not single-homed=True"

# --- two IPv4 on two interfaces, old net-tools "addr:" form, plus a down
#     interface printing 0.0.0.0 (must not count): IPv4: 2 ---
x "client realhost.linux linux
[date]
Sun Nov  8 10:00:00 UTC 2026
[ifconfig]
eth0      Link encap:Ethernet  HWaddr 00:11:22:33:44:55
          inet addr:10.1.2.3  Bcast:10.1.2.255  Mask:255.255.255.0
eth1      Link encap:Ethernet  HWaddr 00:11:22:33:44:66
          inet addr:10.1.9.9  Bcast:10.1.9.255  Mask:255.255.255.0
sit0      Link encap:IPv6-in-IPv4
          inet addr:0.0.0.0  Mask:0.0.0.0" >/dev/null
sleep 0.5
info
assert_contains "Reported IPv4:" "$OUT" "the net-tools IPv4 addresses produced no IPv4 row"
assert_contains "10.1.2.3" "$OUT" "the first net-tools address is not shown"
assert_contains "10.1.9.9" "$OUT" "the second net-tools address is not shown"
assert_not_contains "Reported IPv6:" "$OUT" "an IPv6 row appeared with no IPv6 address"
assert_not_contains "0.0.0.0" "$OUT" "the unspecified address was counted/shown"
assert_contains "Single-homed:</th><td align=left>False" "$OUT" "two IPv4 on the used stack is not single-homed=False"

# --- a clean [hostname-I] list, with a duplicate spelling and excluded
#     addresses mixed in: distinct routable only, deduped numerically ---
x "client realhost.linux linux
[date]
Sun Nov  8 10:00:00 UTC 2026
[hostname-I]
10.0.0.5 10.0.0.5 ::1 fe80::1 2001:0db8:0000:0000:0000:0000:0000:0009" >/dev/null
sleep 0.5
info
assert_contains "2001:db8::9" "$OUT" "the IPv6 address is not shown canonicalized"
assert_contains "10.0.0.5" "$OUT" "the IPv4 address is not shown"
assert_not_contains "10.0.0.5 10.0.0.5" "$OUT" "the duplicate address was not deduped"

# --- HP-UX-style [ifconfig] (netstat -in columns, no inet lines): nothing
#     parseable, so the row is omitted, not shown as "0 addresses". The parser
#     is OS-agnostic, so this content alone exercises the omit path. ---
x "client realhost.linux linux
[date]
Sun Nov  8 10:00:00 UTC 2026
[ifconfig]
Name      Mtu  Network         Address         Ipkts   Opkts
lan0      1500 10.1.0.0        10.1.0.7        12345   6789
lo0       4136 127.0.0.0       127.0.0.1       10      10" >/dev/null
sleep 0.5
info
assert_not_contains "Reported IPv4:" "$OUT" "an unparseable [ifconfig] still produced a Reported IPv4 row"
assert_not_contains "Reported IPv6:" "$OUT" "an unparseable [ifconfig] still produced a Reported IPv6 row"
assert_contains "Single-homed:</th><td align=left>unknown" "$OUT" "no parseable address on the used stack should be single-homed=unknown"

# --- Probe stack is config-derived (hosts.cfg IP + conn=), read fresh by the
#     CGI from hosts.cfg, so vary it and re-render. ---
printf '10.9.9.9 realhost # \n' >"$work/etc/hosts.cfg"
render_live "HOST=realhost&SERVICE=info"
assert_contains "Probe stack:</th><td align=left>IPv4" "$OUT" "an IPv4 hosts.cfg IP with no conn= is not probed IPv4"
printf '10.9.9.9 realhost # conn=2001:db8::99\n' >"$work/etc/hosts.cfg"
render_live "HOST=realhost&SERVICE=info"
assert_contains "Probe stack:</th><td align=left>both" "$OUT" "an IPv4 host with an IPv6 conn= target is not probed on both"

pass "the info page reports the client's addresses per family, the observed source and used-stack single-homed verdict, and the config-derived probe stack"
