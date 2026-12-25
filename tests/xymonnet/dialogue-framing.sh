#!/usr/bin/env bash
#
# The forms of expect that say where a reply ends, other than "ending" with a string.
#
# Every entry ends with an expect on the reply to a second command. That is
# what shows where the first reply was taken to end: stopping early leaves
# lines in the buffer and fails the entry, stopping late waits for a line that
# never comes.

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

# probe NAME REPLY EXPECT-LINE
# One entry against one peer: ask, get REPLY, then a second exchange. Leaves
# xymonnet's output in $out and the colour of the column in $colour.
probe() {
	local name=$1 reply=$2 expect=$3 port i=0

	printf '%s\n' 'recv ask' "send \"$reply\"" 'recv quit' 'send "221 bye\r\n"' 'hold 1' \
		> "$work/$name.script"
	"$work/peer" "$work/$name.script" "$work/$name.obs" > "$work/$name.port" &
	echo $! >> "$work/pids"
	while [ "$i" -lt 50 ]; do [ -s "$work/$name.port" ] && break; sleep 0.1; i=$((i + 1)); done
	port=$(cat "$work/$name.port")
	[ -n "$port" ] || fail "the peer for $name never named a port"

	# On an alias header, tested through the last name: each alias has its own
	# copy of the steps.
	{
		printf '[x%s|%s]\n   send "ask\\r\\n"\n' "$name" "$name"
		printf '   %s\n' "$expect"
		printf '   send "quit\\r\\n"\n   expect "221"\n   port %s\n' "$port"
	} > "$work/home/etc/protocols.cfg"
	printf '127.0.0.1\thost\t# %s\n' "$name" > "$work/home/etc/hosts.cfg"

	out=$(XYMONHOME="$work/home" "$XYMONNET" --no-update --noping --checkresponse \
		--dns=ip --timeout=4 2>&1 || :)
	colour=$(first_line "$(grep -oE "host\.$name (green|yellow|red|clear)" <<<"$out" | awk '{print $2}')")
}

# accepts/rejects NAME REPLY EXPECT-LINE WHY
accepts() {
	probe "$1" "$2" "$3"
	[ "$colour" = green ] || fail "$3 -- $4, but the column is '$colour':
$out"
}
rejects() {
	probe "$1" "$2" "$3"
	case "$colour" in
	yellow|red) ;;
	*) fail "$3 -- $4, but the column is '$colour':
$out" ;;
	esac
}

# refused NAME EXPECT-LINE LOGGED: turned down when the file is read
refused() {
	probe "$1" 'ok\r\n' "$2"
	grep -qF "$3" <<<"$out" || fail "$2 was not reported as \"$3\":
$out"
	grep -q 'refused this definition' <<<"$out" || fail \
		"$2 was reported, but the entry was not refused:
$out"
}

# --- expect code "NNN" -------------------------------------------------------
accepts codemulti '250-one\r\n250-two\r\n250 three\r\n' 'expect code "250"' \
	'a multi-line reply is one reply'
accepts codebare  '250-one\r\n250\r\n' 'expect code "250"' \
	'a last line of the bare code ends the reply'
accepts codeone   '250 ok\r\n' 'expect code "250"' \
	'a single line is a whole reply'
rejects codeother '550 no\r\n' 'expect code "250"' \
	'another code is not the one expected'
refused codeshort 'expect code "25"' 'expect code takes three digits'
refused codealpha 'expect code "2x0"' 'expect code takes three digits'
refused codetail  'expect code "250" ending "250 "' 'expect code takes three digits'

# "code" with no quoted string behind it was already accepted, as the text to
# match.
accepts codeword  'code red\r\n' 'expect code' \
	'an unquoted word is the text to match'

pass "each way of saying where a reply ends stops at that end, and a mistyped one is refused"
