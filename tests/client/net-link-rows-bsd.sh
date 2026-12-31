#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/client/net-link-rows-bsd.sh
#
# Pins that the BSD and macOS clients send in [ifstat] what netstat prints, all
# of it (#1066). They used to drop rows: those of the loopback, and those of an
# interface's addresses on FreeBSD, its <Link> row elsewhere -- the only one of
# an interface that has no address. The server chooses among them.
#
# Run on the [ifstat] block of each script, with a stub for netstat, so it
# does not need the system the script is for.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

ROOT=$(find_root)
work=$(mktempdir)
mkdir "$work/bin"
cat > "$work/bin/netstat" <<'STUB'
#!/bin/sh
cat <<'TXT'
Name    Mtu   Network     Address               Ibytes     Obytes
lo0     32768 <Link#1>                             331        331
lo0     32768 127/8       127.0.0.1                331        331
em0     1500  <Link#2>    52:54:00:12:34:56    2601732     139877
em0     1500  192.168.122 192.168.122.10       2601732     139877
tun0    1500  <Link#3>                             100        200
TXT
STUB
chmod +x "$work/bin/netstat"

for os in freebsd openbsd netbsd darwin; do
	script="$ROOT/client/xymonclient-$os.sh"
	[ -f "$script" ] || skip "$script missing"
	sed -n '/^echo "\[ifstat\]"/,/^echo "\[[a-z]*\]"/p' "$script" | sed '$d' > "$work/block.sh"
	grep -q 'netstat' "$work/block.sh" || fail "$os: the [ifstat] block no longer runs netstat, or was not found"
	out=$(PATH="$work/bin:$PATH" sh "$work/block.sh" 2>"$work/err") || fail "$os: the [ifstat] block exits non-zero"
	assert_equal "" "$(cat "$work/err")" "$os: the [ifstat] block writes to the client's log"
	assert_equal "[ifstat]
$(sh "$work/bin/netstat")" "$out" "$os: [ifstat] is not netstat's output as it is"
done

pass "the BSD and macOS clients send netstat's interface list as it is"
