#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/xymond/channel-locator-broadcast.sh
#
# A xymond_channel feeding two network workers through xymond_locator must
# survive a broadcast message.
#
# xymond posts some messages to every reader of a channel -- "logrotate" on
# every HUP, "reload", "shutdown" -- and xymond_channel queues such a message
# on each of its peers. It queued the same buffer on all of them, and every
# peer frees the message it holds once it is sent: with two peers the buffer
# was freed twice, and glibc aborted the channel ("free(): double free
# detected"). A local worker is one peer, so this took a locator set-up with
# two workers -- and then every log rotation. Each peer now gets its own copy.
#
# Runs real daemons: xymond, xymond_locator, two xymond_rrd network workers,
# and the channel between them; waits until both workers have registered
# with the locator, sends statuses until both hold a host, then HUPs xymond
# and checks the channel is still there and still delivers.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"
# shellcheck source=tests/lib/xymond-daemon.sh
. "$(dirname "$0")/../lib/xymond-daemon.sh"

require_bin XYMOND xymond/xymond
require_bin XYMOND_CHANNEL xymond/xymond_channel
require_bin XYMOND_LOCATOR xymond/xymond_locator
require_bin XYMOND_RRD xymond/xymond_rrd
require_bin XYMONCMD common/xymoncmd
require_bin XYMON common/xymon
XYMONCLIENT="$XYMON"		# free_port() in lib/xymond-daemon.sh pings with it
require_bin LOCATOR lib/xymonlocator

require_shm_segments "$(grep -c 'setup_channel(C_[A-Z_]*, CHAN_MASTER)' "$(find_root)/xymond/xymond.c")"

work=$(mktempdir)
# A port drawn from just below the kernel ephemeral range and pinged free,
# plus the adjacent ports for the other daemons; free_port() is in
# lib/xymond-daemon.sh. A draw below the range is not handed out
# concurrently, so the block stays clear where a blind draw collided.
base=$(free_port) || fail "no free port"
port=$base lport=$((base + 1)) p1=$((base + 2)) p2=$((base + 3))
mkdir -p "$work"/{home/etc,home/tmp,var,logs,rrd1,rrd2}
cat >"$work/home/etc/hosts.cfg" <<'EOF'
127.0.0.11 hosta # noconn
127.0.0.12 hostb # noconn
127.0.0.13 hostc # noconn
127.0.0.14 hostd # noconn
127.0.0.15 hoste # noconn
EOF
cat >"$work/xymonserver.cfg" <<EOF
XYMONHOME="$work/home"
XYMONVAR="$work/var"
XYMONSERVERLOGS="$work/logs"
XYMONTMP="$work/home/tmp"
HOSTSCFG="$work/home/etc/hosts.cfg"
XYMONSERVERHOSTNAME="hosta"
XYMONSERVERIP="127.0.0.1"
XYMSRV="127.0.0.1"
XYMONDPORT="$port"
EOF

pids=""
stop_daemons() {
	"$XYMON" "127.0.0.1:$port" shutdown >/dev/null 2>&1 || true
	stop_process $pids
	for pidfile in "$work/channel.pid" "$work/xymond.pid"; do
		[ -f "$pidfile" ] && stop_process "$(cat "$pidfile")" || true
	done
}
register_cleanup stop_daemons

"$XYMOND_LOCATOR" --listen="127.0.0.1:$lport" --logfile="$work/logs/locator.log" --debug &
pids="$pids $!"
for _ in {1..50}; do
	grep -q "Locator is available" <<<"$("$LOCATOR" "127.0.0.1:$lport" </dev/null 2>/dev/null)" && break
	sleep 0.1
done

for n in 1 2; do
	eval "wport=\$p$n"
	"$XYMONCMD" --env="$work/xymonserver.cfg" "$XYMOND_RRD" --rrddir="$work/rrd$n" \
		--listen="127.0.0.1:$wport" --locator="127.0.0.1:$lport" --locatorweight=2 \
		>"$work/logs/rrd$n.log" 2>&1 &
	pids="$pids $!"
done
# The channel asks the locator where each host goes, and a host asked about
# before any worker has registered is dropped: wait until both have. --debug
# above is what makes the locator log each registration.
registered() { grep -c "Registering server .* handling rrd" "$work/logs/locator.log" 2>/dev/null || true; }
for _ in {1..300}; do
	[ "$(registered)" -ge 2 ] && break
	sleep 0.1
done
[ "$(registered)" -ge 2 ] \
	|| fail "the two xymond_rrd workers did not register with the locator: $(cat "$work/logs/rrd1.log" "$work/logs/rrd2.log")"

# --log: xymond posts "logrotate" on a HUP only when it has a log to rotate.
"$XYMOND" --env="$work/xymonserver.cfg" --hosts="$work/home/etc/hosts.cfg" \
	--listen="127.0.0.1:$port" --pidfile="$work/xymond.pid" --daemon \
	--log="$work/logs/xymond.log"
for _ in {1..100}; do
	"$XYMON" "127.0.0.1:$port" ping >/dev/null 2>&1 && break
	sleep 0.1
done

"$XYMOND_CHANNEL" --env="$work/xymonserver.cfg" --channel=status \
	--locator="127.0.0.1:$lport" --service=rrd \
	--pidfile="$work/channel.pid" --daemon --log="$work/logs/channel.log"
for _ in {1..50}; do [ -s "$work/channel.pid" ] && break; sleep 0.1; done
chanpid=$(cat "$work/channel.pid")

# logs -- what every daemon on the delivery path logged, for a failure message:
# the locator log, written with --debug, holds each registration, down and
# host assignment, which is what tells why a worker got no host.
logs() {
	local n
	for n in channel locator rrd1 rrd2; do
		printf "\n--- %s.log:\n%s" "$n" "$(cat "$work/logs/$n.log" 2>/dev/null)"
	done
}

# status HOST -- one cpu status, which xymond_rrd turns into RRD files.
status() {
	"$XYMON" "127.0.0.1:$port" "status $1.cpu green $(date) up: 3 days, 2 users, 120 procs, load=0.50" \
		|| fail "xymond rejected the status for $1"
}

# Until both workers hold a host: the locator spreads new hosts between them,
# and the channel opens a connection to each on its first message.
#
# The channel's pidfile exists before xymond -> channel -> worker delivery is
# live: the channel still has to attach to xymond's status channel and open a
# connection to each worker, and a status sent into that gap can be missed --
# on the slow emulated OpenBSD lane all four were, reaching no worker (an empty
# channel log, no "Peer not up" and no drop) and failing the test with both
# workers empty, then passing on a rerun. So resend until both workers hold a
# host rather than send once and trust the pipeline was ready: a status is
# current state, so resending it is idempotent, and once the pipeline is up the
# next resend lands.
both=
for i in {1..300}; do
	if [ "$(( (i - 1) % 10 ))" -eq 0 ]; then
		for h in hosta hostb hostc hostd; do status "$h"; done
	fi
	if grep -q host <<<"$(ls "$work/rrd1")" && grep -q host <<<"$(ls "$work/rrd2")"; then both=1; break; fi
	sleep 0.1
done
[ -n "$both" ] || fail "the statuses did not reach both workers: rrd1=$(ls "$work/rrd1") rrd2=$(ls "$work/rrd2")$(logs)"

# HUP: xymond posts "logrotate" to every channel reader, a broadcast.
kill -HUP "$(cat "$work/xymond.pid")"
sleep 2
assert_not_contains "double free" "$(cat "$work/logs/channel.log")" \
	"the channel freed a broadcast message twice"
process_running "$chanpid" \
	|| fail "the channel died on a broadcast message to two workers:$(logs)"

# Still delivering: a host not seen before the HUP reaches a worker.
status hoste
got=
for _ in {1..100}; do
	if grep -q hoste <<<"$(ls "$work/rrd1" "$work/rrd2")"; then got=1; break; fi
	sleep 0.1
done
[ -n "$got" ] || fail "after the broadcast the channel no longer delivered:$(logs)"

pass "xymond_channel survives a broadcast to two locator workers, and keeps delivering"
