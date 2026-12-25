#!/usr/bin/env bash
#
# expect "A" ending dot, against blocks that real servers sent.
#
# dialogue-framing.sh uses blocks written for the purpose. This one replays
# what pop.gmail.com answered to CAPA, over TLS as it was recorded, and
# news.gmane.io to CAPABILITIES and BODY. The article has a line that the
# server dot-stuffed.
#
# No shipped entry asks for a block, hence the entries below.

set -euo pipefail
. "$(dirname "$0")/../lib/assert.sh"
root=$(find_root)

require_bin XYMONNET xymonnet/xymonnet
require_cc

work=$(mktempdir); register_cleanup "rm -rf '$work'"
mkdir -p "$work/home/etc"

make_test_cert "$work/key.pem" "$work/cert.pem" \
	|| fail "the suite's test certificate (tests/lib/test-cert.pem, test-key.pem) could not be copied"

# shellcheck disable=SC2046  # flag lists, split on purpose
"$CC" $(xymon_cflags "$root") $(xymon_sslcflags "$root") -o "$work/peer" "$root/tests/lib/dialogue-peer.c" $(xymon_ldflags "$root") -lssl -lcrypto 2>"$work/cc.log" \
	|| { cat "$work/cc.log" >&2; skip "dialogue-peer does not compile"; }

: > "$work/pids"
register_cleanup "stop_process \$(tr '\n' ' ' < '$work/pids')"

# replay TRANSCRIPT SHOWN < STEPS
# Runs STEPS, the entry, against what TRANSCRIPT recorded. SHOWN is a line of
# the block, as the status has to show it.
replay() {
	local name=$1 shown=$2 port i=0 out
	local transcript="$root/tests/fixtures/realworld/transcripts/$name.transcript"

	sed -n -e 's/^S: \(.*\)$/send "\1\\r\\n"/p' -e 's/^S:$/send "\\r\\n"/p' -e 's/^C: /recv /p' \
		-e 's/^# \[TLS handshake at connect\]$/starttls/p' "$transcript" > "$work/$name.script"
	grep -qxF 'send ".\r\n"' "$work/$name.script" || fail "$transcript holds no block"

	"$work/peer" "$work/$name.script" "$work/$name.obs" "$work/cert.pem" "$work/key.pem" \
		> "$work/$name.port" &
	echo $! >> "$work/pids"
	while [ "$i" -lt 50 ]; do [ -s "$work/$name.port" ] && break; sleep 0.1; i=$((i + 1)); done
	port=$(cat "$work/$name.port")
	[ -n "$port" ] || fail "the peer for $name never named a port"

	{ echo '[block]'; cat; echo "   port $port"; } > "$work/home/etc/protocols.cfg"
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
	grep -qxF -- "$shown" <<<"$out" || fail \
		"the status does not show \"$shown\", a line of the block:
$out"
}

replay pop3s-capa 'SASL PLAIN XOAUTH2 OAUTHBEARER' <<'EOS'
   start tls
   expect "+OK"
   send "capa\r\n"
   expect "+OK" ending dot
   send "quit\r\n"
   expect "+OK"
EOS

replay nntp-capabilities 'XPAT' <<'EOS'
   expect "20"
   send "capabilities\r\n"
   expect "101" ending dot
   send "quit\r\n"
   expect "205"
EOS

# Sent as "..gnu.org", because the mail had a line starting with a dot. The
# status is HTML, hence the &gt;.
grep -q '^S: \.\.gnu\.org/' "$root/tests/fixtures/realworld/transcripts/nntp-article.transcript" \
	|| fail "the recorded article has no dot-stuffed line, so it checks nothing about them"
replay nntp-article '.gnu.org/bugs/?69009&gt;=0A=0A_______________________________________________=' <<'EOS'
   expect "20"
   send "group gmane.comp.printing.groff.bugs\r\n"
   expect "211"
   send "body 16043\r\n"
   expect "222" ending dot
   send "quit\r\n"
   expect "205"
EOS

pass "ending dot reads the blocks pop.gmail.com and news.gmane.io sent, a dot-stuffed line included, through to the reply after them"
