# SPDX-License-Identifier: GPL-2.0-or-later
# shellcheck shell=bash
#
# tests/lib/assert.sh -- minimal helpers for tests/ scenarios.
#
# Source from a test:
#     . "$(dirname "$0")/../lib/assert.sh"
#
# Contract documented in tests/README.md. The intent here is to give
# tests just enough vocabulary to read clearly, without growing into a
# framework. Resist adding features until a concrete test needs one.

# Guard against double-sourcing.
[ -n "${__XYMON_TESTS_ASSERT_SOURCED:-}" ] && return 0
__XYMON_TESTS_ASSERT_SOURCED=1

# make test runs the suite under the configured Makefile, so every test
# starts with what that make hands its children, and none of it is meant
# for a test:
# - XYMONRUNDIR and INSTALLSTATICWWWDIR, exported by build/Makefile.rules,
#   send a test's daemons and scratch installs to the configured system
#   paths, /run/xymon say, which a package build cannot write (#843, #845,
#   #846). A test that needs either sets it itself.
# - MAKEFLAGS, MFLAGS and MAKELEVEL carry the parent's options, its
#   command-line variables and, under "make -j" as debian/rules runs it, its
#   jobserver, which corrupts a probe makefile read from stdin (#733). A make
#   a test runs then starts as it would from a shell.
unset XYMONRUNDIR INSTALLSTATICWWWDIR MAKEFLAGS MFLAGS MAKELEVEL

# ---- result reporting --------------------------------------------------------

# fail MSG -- print on stderr and exit non-zero (CI treats as failure).
fail() {
	printf 'FAIL: %s\n' "$*" >&2
	exit 1
}

# skip REASON -- print on stderr and exit 77 (CI treats as skipped, not failed;
# matches the autotools / autopkgtest convention). Use when a precondition for
# the test is genuinely absent, not to paper over a real failure.
skip() {
	printf 'SKIP: %s\n' "$*" >&2
	exit 77
}

# pass [MSG] -- cosmetic; tests that reach the end without failing already
# pass. Useful only when a test wants to emit a one-line success summary.
pass() {
	printf 'PASS: %s\n' "${*:-ok}"
	exit 0
}

# pass_partial CLAIM [REASON] -- what ran held, but only part of what the test
# covers ran: no sanitizer for the half that needs one, nothing built to drive.
# It exits 0 like any pass, so the runner cannot tell them apart -- hence the
# self-report. Otherwise a half-checked run lands in "passed" and the number
# says more than the suite verified.
pass_partial() {
	if [ -n "${XYMON_TESTS_PARTIAL_LOG:-}" ]; then
		printf '%s\n' "$0" >>"$XYMON_TESTS_PARTIAL_LOG" 2>/dev/null || true
	fi
	if [ -n "${2:-}" ]; then printf 'PARTIAL: %s -- %s\n' "$1" "$2"
	else printf 'PARTIAL: %s\n' "$1"; fi
	exit 0
}

# ---- assertions --------------------------------------------------------------

# assert_equal WANT GOT [MSG]
assert_equal() {
	local want=$1 got=$2 msg=${3:-}
	if [ "$want" != "$got" ]; then
		fail "${msg:+$msg: }expected '$want', got '$got'"
	fi
}

# first_line TEXT -- print TEXT's first line. For "the first match" without
# a pipe into head: head exits after one line, and whatever is still writing
# into the pipe then dies of SIGPIPE, which pipefail turns into a failure of
# the whole command (the race #594 removed for grep -q).
first_line() {
	printf '%s' "${1%%$'\n'*}"
}

# assert_contains NEEDLE HAYSTACK [MSG]
assert_contains() {
	local needle=$1 haystack=$2 msg=${3:-}
	case "$haystack" in
		*"$needle"*) ;;
		*) fail "${msg:+$msg: }'$haystack' does not contain '$needle'" ;;
	esac
}

# assert_not_contains NEEDLE HAYSTACK [MSG]
assert_not_contains() {
	local needle=$1 haystack=$2 msg=${3:-}
	case "$haystack" in
		*"$needle"*) fail "${msg:+$msg: }'$haystack' unexpectedly contains '$needle'" ;;
	esac
}

# assert_match REGEX STRING [MSG] -- bash =~ regex
assert_match() {
	local re=$1 s=$2 msg=${3:-}
	if ! [[ $s =~ $re ]]; then
		fail "${msg:+$msg: }'$s' does not match /$re/"
	fi
}

# assert_not_match REGEX STRING [MSG] -- the negation of assert_match
assert_not_match() {
	local re=$1 s=$2 msg=${3:-}
	if [[ $s =~ $re ]]; then
		fail "${msg:+$msg: }'$s' matches /$re/"
	fi
}

# assert_file_exists PATH [MSG]
assert_file_exists() {
	local p=$1 msg=${2:-}
	[ -e "$p" ] || fail "${msg:+$msg: }file does not exist: $p"
}

# ---- fixtures / cleanup ------------------------------------------------------

# register_cleanup CMD... -- append a cleanup command that runs on EXIT.
# Stackable: each call adds to the chain. Use for temp dirs, killed
# processes, restored files. Tests that need cleanup should call this
# rather than installing their own trap, so multiple registrations
# compose.
#
# CONTRACT: the arguments are joined and stored as a single string that is
# later eval'd (see __xymon_tests_run_cleanups). This is deliberate -- it
# lets a registered command defer glob/expansion to teardown time (the
# mktempdir cleanup below relies on it). The flip side is that any dynamic
# path passed in must be shell-escaped by the caller; a bare
#     register_cleanup rm -rf "$dir"
# word-splits at eval if $dir holds whitespace or metacharacters. Escape it:
#     register_cleanup "rm -rf -- $(printf '%q' "$dir")"
__XYMON_TESTS_CLEANUP_CMDS=()
__xymon_tests_run_cleanups() {
	local rc=$? i
	# Out of whatever directory the test moved into: a test that cd's into
	# its temp dir would otherwise remove its own working directory, which
	# Solaris refuses (rmdir: EINVAL), leaving the dir behind. Cleanups use
	# absolute paths.
	cd / 2>/dev/null || true
	# Run in reverse registration order so teardown mirrors setup.
	for (( i=${#__XYMON_TESTS_CLEANUP_CMDS[@]}-1; i>=0; i-- )); do
		eval "${__XYMON_TESTS_CLEANUP_CMDS[i]}" || true
	done
	exit "$rc"
}
trap __xymon_tests_run_cleanups EXIT
register_cleanup() {
	__XYMON_TESTS_CLEANUP_CMDS+=("$*")
}

# process_running PID -- true while PID is a process that still executes.
# kill -0 alone answers for a zombie too: a process that has exited and stays
# in the table until its parent reaps it. bash reaps its own children, and
# init those it adopts, but not every PID 1 does -- in a container it may be
# a program that never waits, and an orphan then stays a zombie for good.
# Such a process runs no more code and KILL does nothing to it, so it counts
# as gone. Its state is read from ps, as stat on Linux and the BSDs and as s
# on Solaris; where ps gives neither, kill -0 decides, as before. Any other
# state, uninterruptible sleep included, is a process still there.
process_running() {
	local st
	kill -0 "$1" 2>/dev/null || return 1
	st=$(ps -o stat= -p "$1" 2>/dev/null) || st=$(ps -o s= -p "$1" 2>/dev/null) || st=
	case $st in
		*[!\ ]*) ;;
		*) kill -0 "$1" 2>/dev/null; return ;;
	esac
	case $st in *Z*) return 1 ;; esac
	return 0
}

# stop_process [-SIGNAL] PID... -- signal each process (TERM by default) and
# return only once it has exited, sending KILL after 10 seconds. A cleanup
# that only signals returns while the process still runs -- xymond writes its
# checkpoint as it exits -- and the temp dir removed next is written into
# meanwhile: rm -rf fails on it and the dir is left behind. It polls rather
# than waits, so a process that is not this shell's child, as one read from a
# pidfile, is followed too, and it asks process_running, so one that has
# exited and waits for a parent to reap it is not waited for. Empty and dead
# PIDs are ignored, so a cleanup can name a process that never started.
stop_process() {
	local sig=-TERM p n
	case ${1:-} in -*) sig=$1; shift ;; esac
	for p in "$@"; do
		[ -n "$p" ] || continue
		kill "$sig" "$p" 2>/dev/null || continue
		n=0
		while process_running "$p" && [ "$n" -le 110 ]; do
			n=$((n + 1))
			[ "$n" -eq 100 ] && kill -KILL "$p" 2>/dev/null
			sleep 0.1
		done
		wait "$p" 2>/dev/null || true
	done
	return 0
}

# mktempdir -- create a temp dir and arrange its removal on EXIT. Prints the
# path. Callers almost always use TMP=$(mktempdir), and command substitution
# runs in a subshell: anything mktempdir appended to the cleanup array there
# would die with the subshell, leaking the dir (this is exactly what used to
# happen -- /tmp filled with xymon-test.* dirs). So rather than register a
# per-dir cleanup from inside the subshell, every dir is stamped with this
# process's PID and a single glob removal is registered once, below, in the
# parent shell at source time. `$$` is the script's PID even inside $(...),
# so the stamp is stable across the subshell boundary.
__XYMON_TESTS_TMPROOT=${TMPDIR:-/tmp}
__XYMON_TESTS_TMPROOT=${__XYMON_TESTS_TMPROOT%/}
# register_cleanup stores a string that is later eval'd, so a TMPDIR whose
# path carries whitespace or shell metacharacters would word-split or
# mis-parse at teardown -- the rm would target the wrong paths and leak the
# real dir (or worse). Shell-escape the fixed prefix with printf %q and
# append the literal glob unquoted, so the path survives eval intact while
# the trailing * still expands.
__xymon_tests_tmpglob=$(printf '%q' "${__XYMON_TESTS_TMPROOT}/xt.$$.")
register_cleanup "rm -rf -- ${__xymon_tests_tmpglob}*"
mktempdir() {
	local d
	# "xt", not "xymon-test". This path becomes $XYMONTMP, and a test that
	# starts xymond_rrd puts its cache-control socket under it -- which has to
	# fit in sizeof(sun_path), 104 bytes on macOS. The runner nests this
	# directory inside a per-run root, so on macOS, where TMPDIR is already a
	# 49-character /var/folders path, the longer name put XYMONTMP at 93 bytes
	# against a limit of 90 and the socket could not be bound. Six tests failed
	# on it, and only in a full run: run one alone and the per-run level is not
	# there. CI never saw it -- Linux allows 108 bytes and TMPDIR is /tmp.
	d=$(mktemp -d "${__XYMON_TESTS_TMPROOT}/xt.$$.XXXXXX") || fail "mktemp -d failed"
	printf '%s' "$d"
}

# ---- C harness scaffolding ---------------------------------------------------

# Without CC, tests compile with cc -- but a system may have gcc or clang and
# no cc (Solaris 11.4 has only gcc), and then every harness test skipped as
# if there were no compiler at all. Name the one that is there.
if [ -z "${CC:-}" ] && ! command -v cc >/dev/null 2>&1; then
	for __xymon_tests_cc in gcc clang; do
		if command -v "$__xymon_tests_cc" >/dev/null 2>&1; then
			CC=$__xymon_tests_cc
			export CC
			break
		fi
	done
fi

# require_cc -- skip unless a C compiler is present. Sets/keeps CC (default
# cc). For tests that compile a standalone harness with no in-tree libraries.
require_cc() {
	CC=${CC:-cc}
	command -v "$CC" >/dev/null 2>&1 || skip "no C compiler available (CC=$CC)"
}

# asan_usable -- true when $CC can build a sanitized binary AND the result
# runs. Compiling is not the question: distros that ship the sanitizer
# runtime in its own package (Amazon Linux 2023 and the other RPM families,
# where it is libasan/libubsan) link -fsanitize=address happily, and only
# the finished binary fails, at startup, with
#
#     error while loading shared libraries: libasan.so.6: ...
#
# and exit 127. A caller that gated on the compile alone then reads that as
# a crash in the code under test -- the symptom this helper exists to stop.
# So the probe is executed, not just built.
#
# Callers use it to pick between a sanitized build and a plain one, or to
# skip outright when the sanitizer is the point of the test. The verdict
# cannot change inside one test process, so it is computed once.
#
# The probe directory is removed here rather than left to the EXIT trap
# registered at the top of this file: several callers install a trap of
# their own for their work dir, which replaces that one, and the probe
# would then survive the run. A helper cannot assume the shared cleanup is
# still armed by the time it is called, so it cleans up after itself.
asan_usable() {
	if [ -z "${__xymon_tests_asan_usable:-}" ]; then
		local probe
		__xymon_tests_asan_usable=no
		probe=$(mktempdir)
		printf 'int main(void){return 0;}\n' >"$probe/probe.c"
		if "${CC:-cc}" -fsanitize=address,undefined -o "$probe/probe" \
					"$probe/probe.c" 2>/dev/null \
				&& "$probe/probe" >/dev/null 2>&1; then
			__xymon_tests_asan_usable=yes
		fi
		rm -rf "$probe"
	fi
	[ "$__xymon_tests_asan_usable" = yes ]
}

# require_gnu_make -- resolve GNU make into $XYMON_MAKE, or skip.
#
# Every Makefile in the tree is GNU make: lib/Makefile opens with an `ifeq`,
# build/Makefile.rules uses pattern rules. On the BSDs /usr/bin/make is BSD
# make, which stops at the first conditional --
#
#     make: lib/Makefile:10: Invalid line "ifeq ($(LOCALCLIENT),yes)"
#
# -- so a test that ran `make` there hard-failed on a tree that builds
# perfectly well with gmake, which is what the build itself uses.
#
# Resolution order: $MAKE if the caller exported one (autopkgtest, a distro
# build), then gmake, then make. Each candidate must identify itself as GNU
# make; a candidate that exists but is not GNU make is passed over rather
# than trusted, because "a program named make is on PATH" is the assumption
# that produced the failure above.
#
# No GNU make at all is a missing host dependency, so it skips -- same
# contract as a missing compiler (tests/README.md). Resolved once: PATH
# cannot change inside one test process.
require_gnu_make() {
	[ -n "${XYMON_MAKE:-}" ] && return 0
	local candidate
	for candidate in ${MAKE:-} gmake make; do
		command -v "$candidate" >/dev/null 2>&1 || continue
		# Matched on the whole banner rather than `--version | head -1`:
		# every test runs under `set -o pipefail`, and head exiting after
		# the first line can SIGPIPE the writer, failing the pipeline for
		# a candidate that answered correctly.
		case $("$candidate" --version 2>/dev/null) in
			"GNU Make"*) XYMON_MAKE=$candidate; return 0 ;;
		esac
	done
	skip "GNU make not found (the tree's Makefiles are GNU make -- install gmake)"
}

# configure_make -- call before a test runs configure, configure.server or
# configure.client. They stop first of all unless $MAKE, or make(1) when it
# is unset, is GNU make: before any probe a test is about, so a host without
# it would fail the test for the wrong reason (#1043), and on the BSDs, where
# make(1) is BSD make, the test would never reach its probe though gmake is
# there. This exports MAKE as the GNU make require_gnu_make finds, and skips
# when there is none.
configure_make() {
	require_gnu_make
	MAKE=$XYMON_MAKE
	export MAKE
}

# require_c_buildenv ROOT -- skip unless a C compiler, GNU make, and a
# configured tree (include/config.h) are present. The shared baseline for every
# test that compiles a harness against the in-tree libraries, so a new shared
# skip condition lands in one place; a test may still add stricter
# conditions of its own (e.g. "tree already built") next to its call.
#
# A build that writes its own config.h elsewhere -- CMake, in its build
# directory -- says where through XYMON_CFLAGS (see xymon_cflags), and counts
# as configured.
require_c_buildenv() {
	require_cc
	require_gnu_make
	[ -f "$1/include/config.h" ] || [ -n "${XYMON_CFLAGS+set}" ] \
		|| skip "tree not configured (no include/config.h)"
}

# xymon_makevar ROOT NAME -- the value configure wrote for NAME into the
# top-level Makefile (PCRELIBS, RRDLIBS, XYMONLOGDIR, ...). A variable of the
# same name in the environment answers first, as a build with no Makefile
# gives it, the way PCRELIBS always could; with neither, nothing.
xymon_makevar() {
	local root=$1 name=$2
	if [ -n "${!name+set}" ]; then
		printf '%s' "${!name}"
		return 0
	fi
	[ -f "$root/Makefile" ] || return 0
	sed -n "s/^$name *= *//p" "$root/Makefile"
}

# xymon_lib ROOT ARCHIVE -- the path of a library archive (libxymoncomm.a,
# ...) a harness links: ROOT/lib, where make writes it, or XYMON_LIBDIR for a
# build that writes its archives elsewhere -- CMake, in its build directory.
xymon_lib() {
	printf '%s' "${XYMON_LIBDIR:-$1/lib}/$2"
}

# build_xymon_libs ROOT LOGFILE ARCHIVE... -- build the named archives in
# ROOT/lib, dumping the build log on stderr and failing if the build breaks.
# With XYMON_LIBDIR set, the archives come from another build, which is not
# make's to rebuild: each must be there, or the test skips.
build_xymon_libs() {
	local root=$1 log=$2 a
	shift 2
	if [ -n "${XYMON_LIBDIR:-}" ]; then
		for a in "$@"; do
			[ -f "$XYMON_LIBDIR/$a" ] || skip "$a is not built in XYMON_LIBDIR ($XYMON_LIBDIR)"
		done
		return 0
	fi
	require_gnu_make
	# PCREINCDIR is empty when "make -C lib" runs standalone, so an archive that
	# pulls a PCRE object (loadalerts.o in libxymoncomm.a) cannot find <pcre2.h>
	# where PCRE lives under a prefix (FreeBSD: /usr/local/include). Pass the
	# configured tree's PCREINCDIR, as pcre_cflags() already does for a harness.
	"$XYMON_MAKE" -C "$root/lib" PCREINCDIR="$(pcre_cflags "$root")" "$@" >"$log" 2>&1 \
		|| { cat "$log" >&2; fail "cannot build $*"; }
}

# pcre_cflags ROOT -- print the compile flags a harness needs to reach
# <pcre2.h>, or nothing when the header is already on the default search
# path.
#
# Every harness that includes libxymon.h needs this whether or not it uses
# PCRE: libxymon.h pulls in lib/loadalerts.h, which includes <pcre2.h>. The
# harnesses resolved the PCRE *libraries* and assumed the *header*, which
# holds on Linux (/usr/include/pcre2.h) and fails wherever PCRE lives under
# a prefix -- on FreeBSD, /usr/local/include:
#
#     lib/loadalerts.h:20:10: fatal error: 'pcre2.h' file not found
#
# Resolution mirrors the PCRELIBS order already used for the link, most
# specific first: an explicit override, then the configured tree (whose
# PCREINCDIR is by definition what the library being linked was built
# against, and already carries its -I), then pkg-config, then nothing.
pcre_cflags() {
	local root=$1 flags=${PCRECFLAGS:-}
	[ -n "$flags" ] || [ ! -f "$root/Makefile" ] \
		|| flags=$(sed -n 's/^PCREINCDIR *= *//p' "$root/Makefile")
	if [ -z "$flags" ] && command -v pkg-config >/dev/null 2>&1; then
		flags=$(pkg-config --cflags libpcre2-8 2>/dev/null || true)
	fi
	printf '%s' "$flags"
}

# xymon_cflags ROOT -- the include flags a harness compiled against the
# in-tree libraries needs: the tree's own headers, and wherever <pcre2.h>
# lives. Callers add whatever else they need after it (the harness's own
# -iquote ROOT/web or ROOT/xymond, -DSTANDALONE, the RRD defines).
#
# The tree's directories go on the *quoted* path and the PCRE directory on
# the angle-bracket one, because that is how each is included: every in-tree
# header is reached through #include "...", while loadalerts.h asks for
# <pcre2.h>. Putting the tree on the angle-bracket path is what makes
# lib/availability.h answer the macOS SDK's #include <Availability.h> on a
# case-insensitive filesystem (#328).
#
# Bundled into one helper rather than offered as separate flags on purpose.
# Neither mistake here was a wrong flag: each was a flag that every harness
# had to remember for itself. The PCRE path had to be remembered fourteen
# times and eleven compile lines did not remember it; -iquote has to be
# remembered at forty-two flags across nineteen files, and the next harness
# written will have to remember it again. A compile line can no longer say
# where the tree's headers are without also saying how to reach them and
# where pcre2.h is.
#
# It also carries the tree's own CLIENTONLY and LOCALCLIENT defines, asked of
# make the way xymon_ldflags() asks for the link flags: build/Makefile.rules
# adds -DCLIENTONLY=1 to a client tree's CFLAGS, and -DLOCALCLIENT=1 to a
# localclient one. Headers branch on them -- lib/loadalerts.h includes
# <pcre2.h> only for a server or localclient build -- so a harness compiled
# without them on a client tree asks for a header the client build never
# needs, and fails where PCRE is not installed. Only those two: they are what
# a variant changes, and taking every -D would alter a server tree's compile
# lines, which need nothing.
#
# XYMON_CFLAGS is added after them: a build with no top-level Makefile gives
# there where its generated config.h is (-iquote BUILDDIR for CMake) and any
# define its variant needs.
xymon_cflags() {
	local root=$1 probe tok defines=

	if [ -f "$root/Makefile" ]; then
		require_gnu_make
		# shellcheck disable=SC2016  # $(CFLAGS) is make's to expand, not the shell's
		probe='__xymon_cflags:
	@printf "%s\n" "$(CFLAGS)"
'
		for tok in $(printf '%s' "$probe" | "$XYMON_MAKE" -s -C "$root" -f Makefile -f - __xymon_cflags 2>/dev/null); do
			case $tok in -DCLIENTONLY|-DCLIENTONLY=*|-DLOCALCLIENT|-DLOCALCLIENT=*) defines="$defines $tok" ;; esac
		done
	fi
	printf '%s' "-iquote $root/include -iquote $root/lib $(pcre_cflags "$root")$defines${XYMON_CFLAGS:+ $XYMON_CFLAGS}"
}
#
# XYMON_LDFLAGS, set, replaces all of it, for a build with no top-level
# Makefile to ask: its search path, runtime path and the libraries its
# archives need.

# xymon_ldflags ROOT -- the configured link flags for a harness built against
# the in-tree libraries: the library search path, the runtime path, and the
# libraries libxymoncomm.a itself needs (XYMONCOMMLIBS in xymond/Makefile).
#
# The counterpart to xymon_cflags(), and bundled for the same reason: the
# product build gets all of this from $(CFLAGS) and $(RPATHOPT) on its link
# line, while each harness spells its own and so far none carried any of it.
# On the BSDs that costs a link (`ld: cannot find -lpcre2-8`, because
# build/Makefile.FreeBSD keeps -L/usr/local/lib inside CFLAGS) or a run
# (`Shared object "libpcre2-8.so.0" not found`, no rpath).
#
# Asked of make rather than sed'd out of the Makefile: NETLIBS, ZLIBLIBS and
# LIBRTDEF live in the per-OS file the toplevel Makefile includes, and the
# search path has no variable of its own at all - it is embedded in CFLAGS,
# so the -L tokens are picked out of it.
xymon_ldflags() {
	local root=$1 probe out cflags rpath libs tok search=

	if [ -n "${XYMON_LDFLAGS+set}" ]; then
		printf '%s' "$XYMON_LDFLAGS"
		return 0
	fi
	[ -f "$root/Makefile" ] || return 0
	require_gnu_make
	# shellcheck disable=SC2016  # $(CFLAGS) etc. are make's to expand, not the shell's
	probe='__xymon_ldflags:
	@printf "%s\n" "$(CFLAGS)" "$(RPATHOPT)" "$(ZLIBLIBS) $(SSLLIBS) $(NETLIBS) $(LIBRTDEF)"
'
	out=$(printf '%s' "$probe" | "$XYMON_MAKE" -s -C "$root" -f Makefile -f - __xymon_ldflags 2>/dev/null) || return 0

	cflags=$(printf '%s\n' "$out" | sed -n 1p)
	rpath=$(printf '%s\n' "$out" | sed -n 2p)
	libs=$(printf '%s\n' "$out" | sed -n 3p)

	# Only the search path is wanted from CFLAGS; its -I/-D/-W belong to the
	# compile side, which xymon_cflags() already covers.
	for tok in $cflags; do
		case $tok in -L*) search="$search $tok" ;; esac
	done

	# RPATHOPT is $(RPATH)$(RPATHVAL); with no RPATHVAL configured it is a bare
	# "-Wl,--rpath," with nothing after the comma, so drop it rather than hand
	# the linker a dangling flag.
	case $rpath in *,) rpath= ;; esac

	printf '%s' "$search $rpath $libs"
}

# xymon_sslcflags ROOT -- the compile flags the build gives its OpenSSL users,
# for a harness that includes an OpenSSL header.
#
# The build adds $(SSLFLAGS) $(SSLINCDIR) only to the compile lines of the
# files that use OpenSSL (xymonnet/Makefile, for one), never to CFLAGS, so
# xymon_cflags() does not carry them either. Where OpenSSL is outside the
# compiler's default path - Homebrew's keg-only openssl@3 on macOS - a harness
# compiled without them fails on <openssl/ssl.h>. Asked of make, like
# xymon_ldflags(); empty on an unconfigured tree. A build with no top-level
# Makefile -- CMake, an installed package -- gives its own in XYMON_SSLCFLAGS,
# as it gives its binaries' paths to require_bin; set, even empty, it is used
# as it stands.
xymon_sslcflags() {
	local root=$1 probe

	if [ -n "${XYMON_SSLCFLAGS+set}" ]; then
		printf '%s' "$XYMON_SSLCFLAGS"
		return 0
	fi
	[ -f "$root/Makefile" ] || return 0
	require_gnu_make
	# shellcheck disable=SC2016  # $(SSLFLAGS) etc. are make's to expand, not the shell's
	probe='__xymon_sslcflags:
	@printf "%s\n" "$(SSLFLAGS) $(SSLINCDIR)"
'
	printf '%s' "$probe" | "$XYMON_MAKE" -s -C "$root" -f Makefile -f - __xymon_sslcflags 2>/dev/null || true
}

# xymon_ssl_known ROOT -- whether xymon_sslcflags can tell if this build has
# OpenSSL: a configured tree, or XYMON_SSLCFLAGS given. A test that branches
# on HAVE_OPENSSL skips otherwise, rather than take a build it cannot read for
# one without OpenSSL.
xymon_ssl_known() {
	[ -n "${XYMON_SSLCFLAGS+set}" ] || [ -f "$1/Makefile" ]
}

# make_test_cert KEY CERT -- copy the suite's self-signed certificate to CERT
# and its unencrypted key to KEY, for a test's TLS peer.
#
# The pair is checked in, not made by the test: the openssl command is missing
# from many lanes' images, and NetBSD 10 and 11 have no openssl.cnf, without
# which openssl req stops (NetBSD PR 60365). The key is for tests only and
# protects nothing. It is EC P-256, which every crypto policy accepts, valid
# until 9966, and names every host the TLS tests connect to. Made once with:
#
#   openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes \
#     -keyout test-key.pem -out test-cert.pem -days 2900000 -subj /CN=xymon-test \
#     -addext subjectAltName=DNS:mail.test.local,DNS:localhost,IP:127.0.0.1
make_test_cert() {
	local lib

	lib=$(dirname "${BASH_SOURCE[0]}")
	cp "$lib/test-key.pem" "$1" && cp "$lib/test-cert.pem" "$2"
}

# have_ipv6_loopback -- the host has ::1, read from its interface list (ip or
# ifconfig) rather than from the program under test: a test that skips when its
# own daemon cannot bind ::1 would skip on the very bug that stops it binding.
have_ipv6_loopback() {
	local ifs
	ifs=$({ ip -6 addr show 2>/dev/null || true; ifconfig -a 2>/dev/null || true; })
	grep -qE 'inet6 (addr: ?)?::1([/ %]|$)' <<<"$ifs"
}

# require_shm_segments N -- skip unless one process may attach N SysV
# shared-memory segments. xymond attaches one per channel, and macOS ships
# kern.sysv.shmseg=8 against the nine channels xymond sets up, so a stock Mac
# cannot start xymond at all.
#
# Worth a named check rather than letting the run fail: shmat() reports the
# limit as EMFILE, which strerror() renders "Too many open files", so the
# error points at file descriptors and says nothing about the sysctl actually
# responsible. The skip names the knob and the value so it is actionable.
#
# Linux has no comparable per-process cap (SHMSEG is effectively unlimited)
# and exposes no such sysctl, so an absent knob means "no limit to check".
require_shm_segments() {
	local want=$1 have knob found=

	for knob in kern.sysv.shmseg kern.ipc.shmseg; do
		have=$(sysctl -n "$knob" 2>/dev/null) || continue
		case $have in ''|*[!0-9]*) continue ;; esac
		found=$knob
		break
	done
	[ -n "$found" ] || return 0
	[ "$have" -ge "$want" ] && return 0

	skip "$found is $have, need >= $want (xymond attaches one shared-memory segment per channel) -- raise it as root with: sysctl -w $found=$want"
}

# ---- repo location -----------------------------------------------------------

# find_root -- print the absolute path of the repo root, derived from the
# calling test's own location (tests/<area>/<name>.sh -> repo root is two
# dirs up). Independent of cwd, so the test produces the same result
# whether invoked from the repo top, a sibling worktree, or anywhere
# else. Prefer this over `git rev-parse --show-toplevel`, which honours
# cwd and silently picks the wrong tree when a test is launched from
# outside its own worktree.
find_root() {
	cd "$(dirname "${BASH_SOURCE[1]}")/../.." && pwd
}

# tree_find ROOT EXPRESSION... -- the paths under ROOT that the find
# EXPRESSION selects ("-type f -name '*.c'"), relative to ROOT, one per line,
# sorted.
#
# Not the source tree's metadata: .git, and .pc, where quilt keeps the original
# of every file a patch changes. A Debian package build applies its patches
# with quilt, and a test walking the tree there read each patched file twice,
# the second time as it was before the patch: strncat-bounds counted the
# backups as new files (#977). Every test that walks the tree goes through
# here; tests/buildsystem/test-suite-lint.sh refuses a find over $ROOT.
tree_find() {
	local root=$1
	shift
	(cd "$root" && find . \( -path ./.git -o -path ./.pc \) -prune -o \( "$@" \) -print) \
		| sed 's|^\./||' | LC_ALL=C sort
}

# copy_source_tree ROOT DEST -- copy the built tree at ROOT, all but .git, to
# DEST, and print DEST.
#
# For a test that runs make in the tree with paths of its own, such as a
# "make install" into a scratch directory. That make can recompile: environ.o
# follows the build id (lib/Makefile), which changes with an uncommitted edit
# or a new commit, and "make install" recomputes it. Recompiled in the tree
# itself, environ.o keeps the test's paths, and every later test that links
# the library reads them. In a copy, nothing outlives the test.
#
# A plain cp, not cp -p (tests/buildsystem/test-suite-lint.sh refuses
# it), so the copy's timestamps are those of the copying, in no useful order.
# Every file is then given one time: no prerequisite is newer than its target,
# and make rebuilds only what does not depend on time -- environ.o, when the
# copy's build id differs from the one it was built with.
copy_source_tree() {
	local src=$1 dest=$2 f
	mkdir -p "$dest" || fail "cannot create $dest"
	for f in "$src"/* "$src"/.[!.]*; do
		[ -e "$f" ] || continue
		[ "${f##*/}" = .git ] && continue
		cp -R "$f" "$dest/" || fail "cannot copy $f to $dest"
	done
	: > "$dest/.copied" || fail "cannot write in $dest"
	# A dangling symlink cannot be touched; it has no time make would read.
	find "$dest" -exec touch -r "$dest/.copied" {} + 2>/dev/null || true
	printf '%s' "$dest"
}

# ---- binary discovery --------------------------------------------------------

# ---- build products, by variant ---------------------------------------------

# variant_products -- one row per build variant: the products a test may ask
# for, keyed by role, and the path this variant puts each at.
#
# The same program lives at different paths depending on what was built:
# a server build puts the local data analyser at xymond/xymond_client, a
# localclient build at client/xymond_client. A test that hardcodes one path
# skips in the other build even though the program is right there. Stating the
# paths once, here, is what lets one test run against whichever variant a leg
# happens to have built.
#
# A server build carries both common/xymongrep and client/xymongrep; the server
# row names common/, which is what the server package ships.
#
# Every product a test names goes here, server-only ones included: a role
# missing from the table keeps the caller's default path in every build, and
# a test in an area the client builds run then looks for common/ there and
# skips. XYMONCLIENT is the same program as XYMON, under the name the xymond
# tests and free_port() use. One line per variant: product_path() stops at
# the variant's first line.
variant_products() {
	cat <<-'EOF'
		server       XYMON=common/xymon XYMONCLIENT=common/xymon XYMONGREP=common/xymongrep XYMONCMD=common/xymoncmd XYMONLAUNCH=common/xymonlaunch LOGFETCH=client/logfetch MSGCACHE=client/msgcache CLIENTUPDATE=client/clientupdate XYMOND_CLIENT=xymond/xymond_client XYMOND=xymond/xymond XYMOND_CHANNEL=xymond/xymond_channel XYMOND_ALERT=xymond/xymond_alert XYMOND_HISTORY=xymond/xymond_history XYMOND_HOSTDATA=xymond/xymond_hostdata XYMOND_LOCATOR=xymond/xymond_locator XYMOND_RRD=xymond/xymond_rrd TRIMHISTORY=xymond/trimhistory RRDCACHECTL=xymond/rrdcachectl MAILACK=xymond/xymon-mailack XYMONNET=xymonnet/xymonnet XYMONPING=xymonnet/xymonping CONTEST=xymonnet/xymonnetprobe XYMONGEN=xymongen/xymongen SVCSTATUS_CGI=web/svcstatus.cgi SHOWGRAPH=web/showgraph.cgi CSVINFO=web/csvinfo.cgi DATEPAGE=web/datepage.cgi HOSTGRAPHS=web/hostgraphs.cgi SNAPSHOT=web/snapshot.cgi STATUSREPORT=web/statusreport.cgi CONFREPORT=web/confreport.cgi EVENTLOG=web/eventlog.cgi GHOSTLIST=web/ghostlist.cgi CGIWRAP=web/cgiwrap XYMONPROXY=xymonproxy/xymonproxy XYMONFETCH=xymond/xymonfetch LOCATOR=lib/xymonlocator LOADHOSTS=lib/xymonloadhosts STACKIO=lib/xymonstackio AVAILABILITY=lib/xymonavailability
		localclient  XYMON=client/xymon XYMONCLIENT=client/xymon XYMONGREP=client/xymongrep XYMONCMD=client/xymoncmd XYMONLAUNCH=client/xymonlaunch LOGFETCH=client/logfetch MSGCACHE=client/msgcache CLIENTUPDATE=client/clientupdate XYMOND_CLIENT=client/xymond_client
		client       XYMON=client/xymon XYMONCLIENT=client/xymon XYMONGREP=client/xymongrep XYMONCMD=client/xymoncmd XYMONLAUNCH=client/xymonlaunch LOGFETCH=client/logfetch MSGCACHE=client/msgcache CLIENTUPDATE=client/clientupdate
	EOF
}

# An unknown XYMON_VARIANT is indistinguishable from a variant that declares no
# products: product_path returns nothing, the caller skips, and
# `XYMON_VARIANT=sever ./tests/testsuite` finishes green having quietly dropped
# the binary coverage the variant exists to select. Checked where the variant is
# read, so a typo fails the tests it would have silently removed.
validate_variant() {
	[ -n "${XYMON_VARIANT:-}" ] || return 0
	# Checked once per test: require_bin is called for each product a test
	# needs, and the answer cannot change within a run.
	[ -n "${XYMON_VARIANT_CHECKED:-}" ] && return 0
	# Not grep -q: it exits at the first match, the writer can then die of
	# SIGPIPE, and under pipefail a known variant reads as unknown.
	known_variants | grep -xF "$XYMON_VARIANT" >/dev/null \
		|| fail "XYMON_VARIANT='$XYMON_VARIANT' is not a known variant -- expected one of: $(known_variants | tr '\n' ' ' | sed 's/ $//')"
	XYMON_VARIANT_CHECKED=1
}

# known_variants -- the variant names the table above declares, one per line.
# Read from the table rather than written again, so the two cannot disagree.
known_variants() {
	local line
	while read -r line; do
		# shellcheck disable=SC2086  # deliberate: split the row into fields
		set -- $line
		[ -n "${1:-}" ] && printf '%s\n' "$1"
	done <<<"$(variant_products)"
}

# product_declared ROLE -- true when any row mentions ROLE.
#
# Absent from every row is not the same as absent from this variant's row. The
# first means the table says nothing about this product -- so the caller's
# DEFAULT still decides, exactly as it does with no variant declared. The
# second means this variant genuinely does not build it. Collapsing the two
# makes every role the table has not learned yet report as "this build does not
# produce it", which is a confident answer to a question nothing asked.
product_declared() {
	local want_r=$1 line kv
	while read -r line; do
		# shellcheck disable=SC2086
		set -- $line
		shift
		for kv; do [ "${kv%%=*}" = "$want_r" ] && return 0; done
	done <<<"$(variant_products)"
	return 1
}

# product_path VARIANT ROLE -- where VARIANT builds ROLE. Empty when that
# variant does not build it at all, which is a different thing from "the build
# should have produced it and did not" and is reported differently.
product_path() {
	local want_v=$1 want_r=$2 line kv
	while read -r line; do
		# shellcheck disable=SC2086
		set -- $line
		[ "${1:-}" = "$want_v" ] || continue
		shift
		for kv; do
			[ "${kv%%=*}" = "$want_r" ] && { printf '%s\n' "${kv#*=}"; return 0; }
		done
		return 0
	done <<<"$(variant_products)"
}

# require_bin VAR DEFAULT -- ensure $VAR (or DEFAULT if unset) points to an
# executable; export VAR with the resolved path. Skip if the in-tree DEFAULT
# is absent (the binary just wasn't built in this configuration), but FAIL if
# an explicit $VAR override points at nothing: the override is the caller
# asserting the binary exists there (CMake passes the build product's path,
# autopkgtest the installed one), so a dangling path means a broken build or
# package layout -- exactly what those callers run this suite to catch -- and
# must not skip green.
#
# Usage:
#     require_bin XYMONGREP common/xymongrep
#     "$XYMONGREP" --hosts=...
#
# First consumer: tests/common/xymongrep-filter.sh. This helper is what lets
# the same test run against an in-tree build (the DEFAULT path, resolved from
# the repo root), a CMake out-of-source build, or an installed package under
# Debian autopkgtest (both export an absolute $VAR). It is also what makes the
# post-build suite run in .github/workflows/build.yml meaningful (see the note
# there): under tests.yml nothing is built, so require_bin tests skip; after a
# build they execute against the produced binary.
require_bin() {
	local var=$1 default=$2
	local cur=${!var:-}
	local explicit=$cur
	# No override: resolve the in-tree default against the repo root, not cwd.
	# A relative default like ./xymonnet/xymonping is only valid from the repo
	# top; a standalone test launched from elsewhere would otherwise probe the
	# wrong path and skip with 77 even when the binary exists. An explicit env
	# override (absolute path from CMake/autopkgtest) is used verbatim.
	if [ -z "$cur" ]; then
		local rel=$default
		# A declared variant knows better than the caller's default: it says
		# which build this is, and the table says where that build puts the
		# product. Without one -- a developer run, a release tarball, the
		# build-free tests.yml lane -- the default stands.
		# Checked for every product, not only those the table declares: a test
		# run on its own then refuses a misspelt variant as the runner does.
		validate_variant
		if [ -n "${XYMON_VARIANT:-}" ] && product_declared "$var"; then
			rel=$(product_path "$XYMON_VARIANT" "$var")
			[ -n "$rel" ] \
				|| skip "the ${XYMON_VARIANT} build does not produce $var"
		fi
		case $rel in
			/*) cur=$rel ;;
			*)  cur=$(find_root)/$rel ;;
		esac
	fi
	if [ ! -x "$cur" ]; then
		if [ -n "$explicit" ]; then
			fail "$var explicitly set to '$cur' but no executable is there -- broken build or package layout, not a skip"
		fi
		skip "$var ($cur) not built or not executable"
	fi
	# shellcheck disable=SC2163
	export "$var"="$cur"
}

# require_cfg VAR DEFAULT -- ensure $VAR (or DEFAULT if unset) points to a
# config file; export VAR with the resolved path. Same override contract as
# require_bin: a missing in-tree default is a skip, but a missing explicit
# override is a failure because the caller asserted that installed layout.
require_cfg() {
	local var=$1 default=$2
	local cur=${!var:-}
	local explicit=$cur
	if [ -z "$cur" ]; then
		case $default in
			/*) cur=$default ;;
			*)  cur=$(find_root)/$default ;;
		esac
	fi
	if [ ! -f "$cur" ]; then
		if [ -n "$explicit" ]; then
			fail "$var explicitly set to '$cur' but no file is there -- broken build or package layout, not a skip"
		fi
		skip "$var ($cur) not found"
	fi
	# shellcheck disable=SC2163
	export "$var"="$cur"
}
