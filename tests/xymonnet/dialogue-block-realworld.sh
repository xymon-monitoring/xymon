#!/usr/bin/env bash
#
# expect "A" ending dot, against blocks that real servers sent.
#
# dialogue-framing.sh covers dot-stuffing with blocks written for the purpose.
# This one replays what pop.gmail.com answered to CAPA and news.gmane.io to
# CAPABILITIES, so the end of the block is the one those servers send. Neither
# reply has a line starting with a dot, so unstuffing is not checked here.
#
# No shipped entry asks for a block, hence the entries below. The POP3
# conversation was recorded over TLS and is replayed without it.

set -euo pipefail
. "$(dirname "$0")/../lib/assert.sh"
root=$(find_root)

require_bin XYMONNET xymonnet/xymonnet
require_cc

work=$(mktempdir); register_cleanup "rm -rf '$work'"
mkdir -p "$work/home/etc"

# shellcheck disable=SC2046  # flag lists, split on purpose
"$CC" $(xymon_cflags "$root") $(xymon_sslcflags "$root") -o "$work/peer" "$root/tests/lib/dialogue-peer.c" $(xymon_ldflags "$root") -lssl -lcrypto 2>"$work/cc.log" \
	|| { cat "$work/cc.log" >&2; skip "dialogue-peer does not compile"; }

: > "$work/pids"
register_cleanup "stop_process \$(tr '\n' ' ' < '$work/pids')"

# replay TRANSCRIPT GREETING COMMAND REPLY BYE LASTLINE
replay() {
	local name=$1 greeting=$2 command=$3 reply=$4 bye=$5 lastline=$6 port i=0 out
	local transcript="$root/tests/fixtures/realworld/transcripts/$name.transcript"

	sed -n -e 's/^S: \(.*\)$/send "\1\\r\\n"/p' -e 's/^C: /recv /p' "$transcript" > "$work/$name.script"
	grep -qxF 'send ".\r\n"' "$work/$name.script" || fail "$transcript holds no block"

	"$work/peer" "$work/$name.script" "$work/$name.obs" > "$work/$name.port" &
	echo $! >> "$work/pids"
	while [ "$i" -lt 50 ]; do [ -s "$work/$name.port" ] && break; sleep 0.1; i=$((i + 1)); done
	port=$(cat "$work/$name.port")
	[ -n "$port" ] || fail "the peer for $name never named a port"

	cat > "$work/home/etc/protocols.cfg" <<CFG
[block]
   expect "$greeting"
   send "$command\r\n"
   expect "$reply" ending dot
   send "quit\r\n"
   expect "$bye"
   port $port
CFG
	printf '127.0.0.1\thost\t# block\n' > "$work/home/etc/hosts.cfg"

	out=$(XYMONHOME="$work/home" "$XYMONNET" --no-update --noping --checkresponse \
		--dns=ip --timeout=10 2>&1 | tr -d '\r' || :)

	# Green takes the reply to quit, so the block was read to its end, no less
	# and no more.
	grep -qE 'host\.block green' <<<"$out" || fail \
		"the conversation recorded in $transcript did not go green:
$out"
	! grep -q '^MISMATCH' "$work/$name.obs" || fail \
		"$name: the probe sent something else than was recorded:
$(cat "$work/$name.obs")"
	grep -qxF -- "$lastline" <<<"$out" || fail \
		"the status does not show \"$lastline\", the last line of the block:
$out"
}

replay pop3s-capa        '+OK' capa         '+OK' '+OK' 'SASL PLAIN XOAUTH2 OAUTHBEARER'
replay nntp-capabilities '20'  capabilities '101' '205' 'XPAT'

pass "ending dot reads the blocks pop.gmail.com and news.gmane.io sent, through to the reply after them"
