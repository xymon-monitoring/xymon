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
# xymonnet's output, without its CRs, in $out and the colour of the column in $colour.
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
		--dns=ip --timeout=4 2>&1 | tr -d '\r' || :)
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

# --- expect "A" ending dot ---------------------------------------------------
stuffed='+OK list\r\n..hidden\r\n..\r\nx..y\r\nlast\r\n.\r\n'
accepts dotblock "$stuffed" 'expect "+OK" ending dot' \
	'only a line that is a single dot ends the block'
# The status shows the text as it was before stuffing: one dot off the front of
# a line, and none anywhere else.
for line in '.hidden' '.' 'x..y'; do
	grep -qxF -- "$line" <<<"$out" || fail \
		"the status does not show the block's line \"$line\":
$out"
done
if grep -qF '..hidden' <<<"$out"; then
	fail "the status still shows the dot that was added for the transfer:
$out"
fi

# A stuffed line cut between its two dots, a second apart, so in two reads.
split='+OK\r\n."
hold 1
send ".cut\r\n.\r\n'
accepts dotsplit "$split" 'expect "+OK" ending dot' 'a block may take several reads'
grep -qxF '.cut' <<<"$out" || fail \
	"a stuffed line that arrived in two reads is not shown unstuffed:
$out"

# Two blocks in one read, so the first is unstuffed with the second behind it.
two='+OK\r\n..first\r\n.\r\n+OK\r\n..second\r\n.\r\n'
accepts dottwo "$two" 'expect "+OK" ending dot
   expect "+OK" ending dot' 'each expect reads one block'
for line in '.first' '.second'; do
	grep -qxF -- "$line" <<<"$out" || fail \
		"with two blocks in one read, \"$line\" is not shown unstuffed:
$out"
done

# A reply behind the block, in the same read, is not part of it.
accepts dotafter '+OK\r\n.\r\n..plain\r\n' 'expect "+OK" ending dot
   expect ".."' 'the reply after a block is not stuffed'
grep -qxF '..plain' <<<"$out" || fail \
	"a dot was taken off the reply after the block:
$out"

# The control: the same block, with a quoted dot as the terminator.
rejects dotstring "$stuffed" 'expect "+OK" ending "."' \
	'it stops at ..hidden, and the rest is taken for the next reply'
accepts dotempty '+OK\r\n.\r\n' 'expect "+OK" ending dot' 'a block may be empty'
rejects dotnone  '+OK\r\n..\r\n' 'expect "+OK" ending dot' \
	'a stuffed dot is text, so the block never ended'

refused dottypo  'expect "+OK" ending dto' "expect takes only 'ending'"
refused dottail  'expect "+OK" ending dot more' "expect takes only 'ending'"

pass "each way of saying where a reply ends stops at that end, and a mistyped one is refused"
