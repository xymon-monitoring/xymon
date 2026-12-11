#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# tests/libxymon/harness-links-without-pcre.sh
#
# A plain client tree (CLIENTONLY without LOCALCLIENT) compiles no PCRE object:
# lib/loadalerts.h leaves <pcre2.h> out and its libraries hold none, so its
# build need not have PCRE installed. build_harness must then link a harness
# against those libraries without -lpcre2-8. When it fell back to the bare
# library, every libxymon harness failed to link on a client with no PCRE
# ("cannot find -lpcre2-8"). The compiler used here refuses any -lpcre2
# argument, as such a client does, so the link passes only if none is given.

set -euo pipefail
# shellcheck source=tests/lib/assert.sh
. "$(dirname "$0")/../lib/assert.sh"
# shellcheck source=tests/lib/build-harness.sh
. "$(dirname "$0")/../lib/build-harness.sh"

ROOT=$(find_root)
require_c_buildenv "$ROOT"
case " $(xymon_cflags "$ROOT") " in
	*" -DLOCALCLIENT"*) skip "a localclient tree uses PCRE; only a plain client links without it" ;;
	*" -DCLIENTONLY"*) ;;
	*) skip "a server tree uses PCRE; only a plain client links without it" ;;
esac
[ -f "$(xymon_lib "$ROOT" libxymonclient.a)" ] && [ -f "$(xymon_lib "$ROOT" libxymonclientcomm.a)" ] \
	|| skip "tree not built (run make first; the post-build CI suite covers this)"

work=$(mktempdir)
build_xymon_libs "$ROOT" "$work/libbuild.log" libxymonclient.a libxymonclientcomm.a

realcc=$(command -v "${CC:-cc}") || skip "no C compiler (CC=${CC:-cc})"
cat >"$work/cc" <<EOF
#!/bin/sh
for a in "\$@"; do
	case \$a in -lpcre2*) echo "cannot find \$a: this client has no PCRE" >&2; exit 1 ;; esac
done
exec "$realcc" "\$@"
EOF
chmod +x "$work/cc"

HARNESS_CFLAGS="-iquote $ROOT/include -iquote $ROOT/lib" CC="$work/cc" \
	build_harness "$work" "$work/harness" "$ROOT/tests/libxymon/anchorsafe-harness.c" \
	libxymonclient.a libxymonclientcomm.a

assert_equal "a_b" "$("$work/harness" "a b")" \
	"the harness linked without PCRE does not run"

pass "a plain client tree links a libxymon harness without PCRE"
