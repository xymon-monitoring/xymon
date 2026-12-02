#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/buildsystem/tasks-admin-senders-loopback.sh
#
# xymond restricts the administrative commands -- drop and rename -- to
# --admin-senders (xymond.c), and the shipped tasks.cfg.DIST names the loopback
# there so "xymon localhost drop ..." works from the server itself. xymond now
# also checks IPv6 senders, so the IPv6 loopback ::1 must be trusted just as
# 127.0.0.1 is: without it, the command is refused the moment /etc/hosts
# resolves localhost to ::1 first, with nothing but a line in xymond.log.
#
# A contract over the shipped configuration, not a test of the sender check
# itself (tests/libxymon covers oksender). It fails the day the shipped
# --admin-senders drops a loopback family.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"

ROOT=$(find_root)
cfg="$ROOT/xymond/etcfiles/tasks.cfg.DIST"
[ -f "$cfg" ] || fail "shipped config missing: $cfg"

line=$(grep -- '--admin-senders=' "$cfg") \
	|| fail "tasks.cfg.DIST names no --admin-senders, so the admin commands are unrestricted"

case "$line" in
	*127.0.0.1*) ;;
	*) fail "tasks.cfg.DIST --admin-senders does not name the IPv4 loopback 127.0.0.1" ;;
esac

case "$line" in
	*::1*) ;;
	*) fail "tasks.cfg.DIST --admin-senders does not name the IPv6 loopback ::1: an admin command from localhost over IPv6 is refused" ;;
esac

pass "the shipped --admin-senders names both loopbacks, 127.0.0.1 and ::1"
