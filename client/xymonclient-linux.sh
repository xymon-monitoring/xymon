#!/bin/sh
#----------------------------------------------------------------------------#
# Linux client for Xymon                                                     #
#                                                                            #
# Copyright (C) 2005-2011 Henrik Storner <henrik@hswn.dk>                    #
#                                                                            #
# This program is released under the GNU General Public License (GPL),       #
# version 2. See the file "COPYING" for details.                             #
#                                                                            #
#----------------------------------------------------------------------------#
#
# $Id$

echo "[date]"
date
echo "[uname]"
uname -rsmn
echo "[osversion]"
if [ -x /bin/lsb_release ]; then
	/bin/lsb_release -r -i -s | xargs echo
	/bin/lsb_release -a 2>/dev/null
elif [ -x /usr/bin/lsb_release ]; then
	/usr/bin/lsb_release -r -i -s | xargs echo
	/usr/bin/lsb_release -a 2>/dev/null
elif [ -f /etc/redhat-release ]; then
	cat /etc/redhat-release
elif [ -f /etc/gentoo-release ]; then
	cat /etc/gentoo-release
elif [ -f /etc/debian_version ]; then
	echo -n "Debian "
	cat /etc/debian_version
elif [ -f /etc/S?SE-release ]; then
	cat /etc/S?SE-release
elif [ -f /etc/slackware-version ]; then
	cat /etc/slackware-version
elif [ -f /etc/mandrake-release ]; then
	cat /etc/mandrake-release
elif [ -f /etc/fedora-release ]; then
	cat /etc/fedora-release
elif [ -f /etc/arch-release ]; then
	cat /etc/arch-release
fi
echo "[uptime]"
uptime
# Only where who exists: BusyBox (OpenWrt) ships none, and an absent who would
# both error to the log and leave an empty [who] section. No section at all is
# the honest report -- the host has no logged-in-user data to give.
if command -v who >/dev/null 2>&1; then
	echo "[who]"
	who
fi
echo "[df]"
# fs_mounts : one "TYPE<tab>MOUNTPOINT<tab>DEVICE" line per mount. Linux reads
# /proc/mounts, which cannot block on a dead server and needs no fork; the BSD
# and macOS clients read mount(8). Same output either way, so probe_dir_is_local()
# and the remote-set awk below are the same code in all five clients, and a test
# replaces this one function instead of rewriting a path only Linux has.
fs_mounts()
{
	[ -r /proc/mounts ] || return 1
	# Decode \040, then \134 by split/concat (a gsub replacement backslash
	# differs between mawk and gawk). \011/\012 stay escaped: the rows are
	# tab- and newline-delimited, so decoding them would truncate the path.
	# The device follows as a third column; it is decoded the same way.
	awk '{ mp = $2; gsub(/\\040/, " ", mp); n = split(mp, s, /\\134/); mp = s[1]; for (i = 2; i <= n; i++) mp = mp "\\" s[i]; dev = $1; gsub(/\\040/, " ", dev); m = split(dev, d, /\\134/); dev = d[1]; for (i = 2; i <= m; i++) dev = dev "\\" d[i]; printf "%s\t%s\t%s\n", $3, mp, dev }' /proc/mounts
}

# fs_filesystems : the filesystem types the kernel knows, "nodev" first where
# the type has no backing device. Linux only -- the other clients exclude by
# name, not by this list.
fs_filesystems()
{
	[ -r /proc/filesystems ] || return 1
	while read -r _dev _type; do printf '%s %s\n' "$_dev" "$_type"; done < /proc/filesystems
}

# Default: exclude every nodev (pseudo) filesystem in df/inode output, except
# rootfs. The always-100%-full read-only images (iso9660, squashfs) are not
# nodev types and are excluded via XYMONCLIENT_FS_EXCLUDE_TYPES below.
# The status is the helper's, not awk's: a pipeline reports its last command,
# and awk succeeds happily on no input at all - which is what an unreadable
# list looks like from there.
if _fslist=$(fs_filesystems); then
	EXCLUDES=$(printf '%s\n' "$_fslist" | awk '$1 == "nodev" && $2 != "rootfs" { printf "%s%s", sep, $2; sep=" " }')
else
	# Only the dynamic nodev exclusions are disabled here; the EXCLUDE_TYPES
	# defaults (iso9660/squashfs) and the local-only df -l behavior still apply.
	echo "xymonclient-linux: /proc/filesystems not readable, dynamic nodev exclusions disabled (EXCLUDE_TYPES and df -l still apply)" >&2
	EXCLUDES=""
fi
# Filesystem types are literal tokens, so pathname expansion must not turn a
# configured type such as "fuse.*" into filenames from the working directory.
case $- in
	*f*) FSRESTOREGLOB=no ;;
	*) FSRESTOREGLOB=yes; set -f ;;
esac
# XYMONCLIENT_FS_INCLUDE_TYPES: whitespace-separated FS types to surface even
# though they are flagged nodev and would otherwise be dropped. Defaults to the
# real local filesystems that merely happen to be nodev: zfs (pools have no
# single block device), virtiofs (VM-shared storage), tmpfs (RAM-backed -- the
# noisy /run* tmpfs mounts are filtered server-side in analysis.cfg), and jffs2
# and ubifs (flash on an MTD/UBI device -- an OpenWrt router's writable
# /overlay, the one filesystem on it that fills up). Set to "" to restore the
# historical "exclude every nodev type" behaviour, or add remote types e.g.
# "nfs nfs4 ceph" (which also needs XYMONCLIENT_FS_DF_LOCAL_ONLY=no, since df -l
# hides remote mounts).
: "${XYMONCLIENT_FS_INCLUDE_TYPES=zfs virtiofs tmpfs jffs2 ubifs}"
if [ -n "$XYMONCLIENT_FS_INCLUDE_TYPES" ]; then
	# Exact token comparison -- a type is matched literally, never as a
	# regex/glob, so e.g. "fuse.sshfs" cannot collide with another token.
	keep=""
	for e in $EXCLUDES; do
		drop=no
		for t in $XYMONCLIENT_FS_INCLUDE_TYPES; do
			[ "$e" = "$t" ] && { drop=yes; break; }
		done
		[ "$drop" = no ] && keep="$keep $e"
	done
	EXCLUDES="$keep"
fi
# XYMONCLIENT_FS_EXCLUDE_TYPES: whitespace-separated FS types to ALSO exclude,
# on top of the nodev default. Defaults to "iso9660 squashfs fuse.snapfuse" --
# read-only images reported 100% full by design (snaps mount as squashfs, or as
# fuse.snapfuse where snapd falls back to FUSE), none a nodev type, so they must
# be named here. Matching is on the exact df type token; nodev types (overlay,
# bare fuse, ...) are already excluded, so other effective entries name a
# non-nodev type, e.g. adding "fuse.sshfs vfat" to drop a specific FUSE subtype
# and a device-backed mount. Set to "" to monitor these too.
: "${XYMONCLIENT_FS_EXCLUDE_TYPES=iso9660 squashfs fuse.snapfuse}"
if [ -n "$XYMONCLIENT_FS_EXCLUDE_TYPES" ]; then
	for t in $XYMONCLIENT_FS_EXCLUDE_TYPES; do
		case " $EXCLUDES " in
			*" $t "*) ;;  # already in list
			*) EXCLUDES="$EXCLUDES $t" ;;
		esac
	done
fi
[ "$FSRESTOREGLOB" = yes ] && set +f
# XYMONCLIENT_FS_DF_LOCAL_ONLY: defaults to "yes" (current upstream behavior,
# passes -l to df). Set to "no" to drop -l so that remote filesystems
# (nfs, ceph, ...) appear in the output.
DFLOCALONLY="${XYMONCLIENT_FS_DF_LOCAL_ONLY:-yes}"
case "$DFLOCALONLY" in
	yes|no) ;;
	*)
		echo "xymonclient-linux: invalid XYMONCLIENT_FS_DF_LOCAL_ONLY '$DFLOCALONLY', using yes" >&2
		DFLOCALONLY=yes
		;;
esac
# XYMONCLIENT_FS_REMOTE_DF_BUDGET: seconds to wait for the remote df probe
# before giving up for this cycle (default 30, capped at 3600; non-numeric,
# empty or zero -> 30). A poll BUDGET, not a kill timeout: a df wedged on a
# dead server sits in uninterruptible D-state where even SIGKILL is ignored,
# so it is left running and picked up on a later cycle rather than killed.
DFBUDGET="${XYMONCLIENT_FS_REMOTE_DF_BUDGET:-30}"
case "$DFBUDGET" in
	*[!0-9]*|'') DFBUDGET=30 ;;
	*[1-9]*) ;;
	*) DFBUDGET=30 ;;
esac
[ "$DFBUDGET" -le 3600 ] 2>/dev/null || DFBUDGET=3600

# XYMONCLIENT_FS_REMOTE_HARDBLOCK_TYPES: the df types whose stat() hard-blocks
# when the server is unreachable. Shipped as a built-in list so no site has to
# maintain one; assign the variable to override it. Only consulted with
# DF_LOCAL_ONLY=no, since df -l keeps these mounts out entirely -- and by
# run_df_named, for a df that has no -l to keep them out.
: "${XYMONCLIENT_FS_REMOTE_HARDBLOCK_TYPES=nfs nfs4 cifs smb3 ceph glusterfs fuse.glusterfs lustre afs}"
DFPROBEDIR="${XYMONTMP:-/tmp}"

# BEGIN SHARED probe_dir_is_local (generated by build/mkclientshared.sh from client/shared/probe_dir_is_local.sh; edit there)
# probe_dir_is_local DIR : true when DIR is not itself on a hard-blocking
# filesystem. Decided purely from the mount list by longest mount-point prefix,
# and deliberately WITHOUT stat()ing DIR: if DIR were on the wedged mount, even
# `test -w DIR` would block in D-state inside the very fail-safe meant to
# prevent that. Symlinks are not resolved for the same reason (readlink would
# stat), so keep XYMONTMP on a real local path.
probe_dir_is_local()
{
	# The helper's status, not the pipeline's: a pipeline reports its last
	# command, and awk succeeds on no input at all -- which is what an
	# unreadable mount list looks like from there. Answering "local" then
	# sends the probe at a directory that may sit on the wedged mount this
	# exists to keep away from.
	_pdlm=$(fs_mounts) || return 1
	# dir via ENVIRON, not -v: -v escape-processes backslashes (gawk: \c -> c).
	printf '%s\n' "$_pdlm" | _pdldir="$1" awk -F'\t' -v types="$XYMONCLIENT_FS_REMOTE_HARDBLOCK_TYPES" '
		BEGIN { dir = ENVIRON["_pdldir"] }
		BEGIN { n = split(types, a, /[ \t]+/); for (i = 1; i <= n; i++) t[a[i]] = 1 }
		{
			mp = $2
			if (dir == mp || mp == "/" || substr(dir, 1, length(mp) + 1) == mp "/") {
				if (length(mp) >= length(best)) { best = mp; besttype = $1 }
			}
		}
		END { exit (besttype in t) ? 1 : 0 }
	'
}
# END SHARED probe_dir_is_local

# fs_procname PID : the command name of a running process. Linux answers from
# /proc, with no external command at all; the BSD and macOS clients answer with
# ps. Named so that df_sentinel() stays identical across the five clients, and
# so a test replaces the primitive rather than rewriting a path only Linux has.
fs_procname()
{
	[ -r "/proc/$1/comm" ] || return 0
	read -r _name < "/proc/$1/comm" || return 0
	printf '%s\n' "$_name"
}

# fs_procalive PID : true while PID is a process that still runs. kill -0
# alone answers for a zombie too -- a process that has exited and stays in
# the table until its parent reaps it -- and a df left behind by an earlier
# cycle is an orphan, reaped by PID 1. Where PID 1 is not an init, in a
# container for one, nothing reaps it: it stays a zombie for good, and read
# as a df still wedged it kept the mount unavailable for as long. The state
# is the field after the name in /proc/PID/stat, and the name may hold
# blanks and parentheses, so it is taken after the last ") ". No external
# command, as for the name; without /proc, kill -0 decides, as it did.
# The ") " is quoted and kept out of the case word: ksh93, /bin/sh on
# Solaris, reads a bare ")" there as the end of the word.
fs_procalive()
{
	kill -0 "$1" 2>/dev/null || return 1
	[ -r "/proc/$1/stat" ] || return 0
	read -r _stat < "/proc/$1/stat" || { kill -0 "$1" 2>/dev/null; return; }
	_stat=${_stat##*") "}
	case $_stat in
	  Z*) return 1 ;;
	esac
	return 0
}

# BEGIN SHARED df_sentinel (generated by build/mkclientshared.sh from client/shared/df_sentinel.sh; edit there)
# df_sentinel TAG ARGS... : df for the remote set with at most ONE outstanding
# probe per TAG. Prints rows (header stripped); returns 0 with data, 124 when
# unavailable. A wedged df cannot be killed, so it is left running and detected
# on the next cycle through a pidfile -- orphans never accumulate, and it
# recovers by itself once the server returns.
df_sentinel()
{
	_tag="$1"; shift
	_probe="$DFPROBEDIR/df-probe-$_tag"; _pidf="$_probe.pid"

	probe_dir_is_local "$DFPROBEDIR" || return 124

	# Claim the probe before starting it, or two cycles both find no pidfile
	# and both start a df -- and only the last pid written is recorded, so the
	# others pile up untracked, and these cannot be killed.
	#
	# The claim goes to a private file and is hard-linked into place: link
	# fails if the target exists, so one cycle wins, and what it publishes is
	# complete the moment it is visible. "set -C" gave exclusivity but not
	# that -- O_EXCL makes the create atomic, not the create-and-write, and a
	# reader in between saw an empty string, took it for a stale entry, and
	# started a probe on top of the first (@SoundGoof). Winning also proves
	# the directory is writable before any df runs.
	#
	# The redirect is wrapped in a subshell because a redirection error on a
	# special builtin kills the shell under dash instead of returning non-zero,
	# and then "return 124" never runs.
	#
	# The claim names the claiming shell and is replaced by df's pid below, so
	# a cycle killed in the gap leaves a dead pid, collected like any finished
	# probe, rather than a marker nothing clears.
	_tmpf="$_pidf.$$"
	if ! ( echo "claim:$$" > "$_tmpf" ) 2>/dev/null; then
		rm -f "$_tmpf"
		return 124
	fi
	# "-d" first: link into a directory puts the file *inside* it, so a
	# directory where the pidfile belongs would look like a won claim while
	# nothing recorded the pid. The old redirect simply failed there, and that
	# is the behaviour to keep: unclaimable means unavailable, not a probe
	# nobody tracks.
	if [ -d "$_pidf" ] || ! ln "$_tmpf" "$_pidf" 2>/dev/null; then
		_old=$(cat "$_pidf" 2>/dev/null)
		case "$_old" in
			claim:*)
				# Another cycle holds the claim and has not started its df yet.
				_c=${_old#claim:}
				[ -n "$_c" ] && fs_procalive "$_c" && { rm -f "$_tmpf"; return 124; }
				;;
			?*)
				# A df we recorded. Still wedged? The command name is
				# checked so a recycled PID does not look like one.
				# fs_procname() is where each OS reads it -- /proc on Linux,
				# ps elsewhere -- and neither touches the filesystem, so a
				# wedged mount cannot block the check. Basename, because the
				# name is short on Linux and the BSDs, the full path on macOS.
				# fs_procalive(), not kill -0: a df that has exited and that
				# nothing reaps keeps its PID, and on Linux its name.
				_c=$(fs_procname "$_old")
				_c=${_c##*/}
				if fs_procalive "$_old"; then
					case "$_c" in
					  df) rm -f "$_tmpf"; return 124 ;;
					  "")
						# The two mistakes are not equally cheap. Restarting
						# a probe that is in fact still running leaves another
						# df on a dead server, and those cannot be killed;
						# keeping a mount unavailable for a cycle is visible
						# and bounded. So when the name cannot be read at all
						# -- no ps in a minimal container, no /proc, a pid
						# that just went away -- assume the probe is ours.
						echo "xymonclient: cannot read the command name of pid $_old; assuming the remote df is still running" >&2
						rm -f "$_tmpf"
						return 124
						;;
					esac
				fi
				;;
		esac
		# It finished after we stopped waiting. Its output is not usable: we
		# were not there to see the exit status, so a truncated file is
		# indistinguishable from a complete one, and its age is unknown.
		if [ ! -e "$_pidf" ]; then
			# The link failed with nothing in its way, so this filesystem does
			# not do hard links -- XYMONTMP pointed somewhere exotic. Every
			# cycle then reports the guarded mounts unavailable and never
			# probes: red rather than a false green, but saying nothing about
			# why. Say it.
			echo "xymonclient: cannot claim the remote df probe in $_pidf (does $DFPROBEDIR support hard links?)" >&2
			rm -f "$_tmpf"
			return 124
		fi
		# Discard and re-probe -- fresh data next cycle beats stale or partial
		# data now. One retry only: if another cycle claims it first, that
		# cycle owns the probe and this one waits its turn.
		rm -f "$_pidf" "$_probe"
		[ -d "$_pidf" ] && { rm -f "$_tmpf"; return 124; }
		ln "$_tmpf" "$_pidf" 2>/dev/null || { rm -f "$_tmpf"; return 124; }
	fi
	rm -f "$_tmpf"

	# Never run a synchronous remote df here: a foreground df would reintroduce
	# the hang this exists to prevent.
	( : > "$_probe" ) 2>/dev/null || { rm -f "$_pidf"; return 124; }
	df "$@" > "$_probe" 2>/dev/null &
	_pid=$!
	# Publish the pid the same way the claim was published: a plain
	# "> $_pidf" truncates before it writes, and a cycle reading in that
	# interval sees an empty file, removes it, and starts a second probe --
	# leaving this one's df running with nothing recording it (@SoundGoof).
	# A rename within one directory replaces the claim in a single step, so a
	# reader gets either the whole claim or the whole pid.
	if ! ( printf '%s\n' "$_pid" > "$_tmpf" ) 2>/dev/null || ! mv -f "$_tmpf" "$_pidf" 2>/dev/null; then
		rm -f "$_tmpf"
		# The pre-flight passed and this still failed, so a df is running that
		# the next cycle cannot recognise. The claim is still in place and this
		# shell outlives the budget, so no second probe starts meanwhile. Say
		# so: an operator seeing repeated unavailable rows needs to know a df
		# may be outstanding.
		echo "xymonclient: cannot record remote df pid in $_pidf" >&2
	fi
	_n=0
	while kill -0 "$_pid" 2>/dev/null; do
		[ "$_n" -ge "$DFBUDGET" ] && break
		sleep 1; _n=$((_n + 1))
	done
	if kill -0 "$_pid" 2>/dev/null; then
		return 124			# budget spent; leave it running as the sentinel
	fi
	wait "$_pid"; _rc=$?
	rm -f "$_pidf"
	# A df that failed is unavailable, whatever it printed. The exception is a
	# tag ending in "-named": that caller named local mount points, where a df
	# that could not read one of them still answered for the others. Not one
	# ended by a signal, nor one whose output does not end with its line: a df
	# that could not write, on a full $XYMONTMP, exits non-zero as well, and
	# what it left is cut short. By the tag, not a variable: nothing in the
	# client's environment can turn it on for the remote set, where a row left
	# out reads as a healthy filesystem.
	if [ "$_rc" -ne 0 ]; then
		case "$_tag" in
			*-named)
				if [ "$_rc" -ge 128 ] || [ ! -s "$_probe" ] || [ -n "$(tail -c 1 "$_probe")" ]; then
					rm -f "$_probe"; return 124
				fi
				;;
			*) rm -f "$_probe"; return 124 ;;
		esac
	fi
	sed -e '1d' "$_probe"; rm -f "$_probe"
	return 0
}
# END SHARED df_sentinel

# opt_refused TOOL STDERR : true when what TOOL wrote is a BusyBox applet
# refusing an option, "TOOL: unrecognized option: l" or "TOOL: invalid option
# -- 'l'", first thing on its stderr. An applet that refuses an option has
# done nothing else. The word "option" anywhere is not enough: a df that
# printed its rows and then failed on /mnt/options would match.
opt_refused()
{
	case $2 in
		"$1: unrecognized option"*|"$1: invalid option"*) return 0 ;;
	esac
	return 1
}

# df_filtered ARGS... : df with the options that filter the mount list, -l
# and -x. Status 64 when this df refuses an option, which BusyBox df does for
# both: it then printed nothing, and what it said is not passed on, since
# run_df_named answers instead. Any other complaint goes to stderr once df has
# finished, with df's own status -- but for a 64 of df's own, sent on as 1,
# since 64 is the answer kept for a refusal.
# Known from what df says, not from a probe run beforehand: a df that takes the
# options is called once, exactly as before.
df_filtered()
{
	{ _dferr=$(df "$@" 2>&1 >&3 3>&-); _dfrc=$?; } 3>&1
	if [ "$_dfrc" -ne 0 ] && opt_refused df "$_dferr"; then
		return 64
	fi
	[ -z "$_dferr" ] || printf '%s\n' "$_dferr" >&2
	[ "$_dfrc" -eq 64 ] && return 1
	return "$_dfrc"
}

# df_by_mountpoint : df rows on stdin, one row per mount point on stdout. A df
# without -l answers for the filesystem a path is on, by the first mount it
# finds of that device: two mount points of one device come back as one mount
# point twice. Once is what there is to report. By mount point, what follows
# the fifth column as it is written: the two answers are two readings, and on
# a filesystem being written their figures can differ. A row short of six
# columns has no mount point to go by and is passed on as it came.
df_by_mountpoint()
{
	awk '{
		if (NF < 6) { print; next }
		k = $0
		for (i = 1; i <= 5; i++) sub(/^[ \t]*[^ \t]+[ \t]+/, "", k)
		if (!(k in seen)) { seen[k] = 1; print }
	}'
}

# df_named_header INODEFLAG : the header run_df_named's rows go under.
df_named_header()
{
	if [ "$1" = yes ]; then
		echo "Filesystem Inodes IUsed IFree IUse% Mounted on"
	else
		echo "Filesystem 1024-blocks Used Available Capacity Mounted on"
	fi
}

# run_df_named INODEFLAG : the same rows from a df that has neither -l nor -x.
# The filter those options apply is applied here, on the mount list: the mount
# points left are named to df, the excluded types and the hard-blocking ones
# are not. A device that only looks remote is not sorted out, as -l does; the
# types are what this client is told about.
#
# Naming a mount point does not keep such a df away from the others: BusyBox
# df stat()s every mount listed before the one it was given. And the types are
# all this client knows of a mount: a remote one whose type is not in the
# hard-blocking list is named with the rest. So this df always runs behind the
# sentinel, as the remote set does, and one that does not answer is a
# collection that failed, not a client that hangs. A df that could not read
# one mount point, under a directory closed to this user, exits non-zero and
# has answered for the others: the "-named" tags make the sentinel keep those
# rows.
#
# The inode report needs -i, which BusyBox df has on some builds (Alpine) and
# not on others (OpenWrt). Its usage line is asked, "df [-PkmhTai] ...": that
# touches no filesystem, where trying -i behind the sentinel could not tell a
# df that refused it from one that did not answer. Status 65 without -i: an
# empty section is then a host with no inode data, which is what it is.
# Where it has -i, such a df heads the columns "Used", "Available" and
# "Capacity"; the header GNU df writes is sent in its place, since that is
# the one the server reads an inode report by.
run_df_named()
{
	_nopt=""; _ntag=disk-named; _ninodes="$1"
	if [ "$1" = yes ]; then
		case $(df --help 2>&1 | sed -n 's/^Usage: df \[-\([A-Za-z]*\)\].*/\1/p') in
			*i*) ;;
			*) return 65 ;;
		esac
		_nopt=-i; _ntag=inode-named
	fi
	_nm=$(fs_mounts) || return 1
	_nkeep=$(printf '%s\n' "$_nm" | awk -F'\t' -v excl="$EXCLUDES" -v hard="$XYMONCLIENT_FS_REMOTE_HARDBLOCK_TYPES" '
		BEGIN {
			n = split(excl, a, /[ \t]+/); for (i = 1; i <= n; i++) x[a[i]] = 1
			m = split(hard, b, /[ \t]+/); for (i = 1; i <= m; i++) h[b[i]] = 1
		}
		# A mount point is what its last mount is: one of a kept type under
		# one of an excluded or hard-blocking type is not named, since df
		# would answer for the one on top.
		!($2 in last) { order[++n2] = $2 }
		{ last[$2] = $1 }
		END {
			for (i = 1; i <= n2; i++) {
				t = last[order[i]]
				if (!(t in x) && !(t in h)) print order[i]
			}
		}')
	[ -n "$_nkeep" ] || return 1
	case $- in *f*) _ng=no ;; *) _ng=yes; set -f ;; esac
	_noifs=$IFS; IFS='
'
	set -- -P $_nopt
	# Split on newline only, as for the remote set in run_df.
	# shellcheck disable=SC2086
	for _m in $_nkeep; do set -- "$@" "$_m"; done
	IFS=$_noifs
	[ "$_ng" = yes ] && set +f

	# The sentinel hands back the rows without their header, and nothing of
	# what df said. Such a df writes a row for each operand it could read: fewer
	# rows than operands is a mount point left out of the report, which the
	# server cannot tell from one that is not there. Said in the client's log,
	# then, since which one it was is not known here.
	_nasked=$(($# - 1)); [ -z "$_nopt" ] || _nasked=$((_nasked - 1))
	if ! _nrows=$(df_sentinel "$_ntag" "$@"); then
		# A df that failed, one that did not answer in time, one still out
		# from an earlier run, a $XYMONTMP the probe cannot use: the sentinel
		# does not say which, and "df exited 124" names none of them.
		echo "xymonclient-linux: no usable answer from the df probe $DFPROBEDIR/df-probe-$_ntag: df failed, did not answer in time, is still out from an earlier run, or that directory cannot be written to" >&2
		return 124
	fi
	[ -n "$_nrows" ] || return 1
	_ngot=$(printf '%s\n' "$_nrows" | grep -c .)
	[ "$_ngot" -ge "$_nasked" ] || echo "xymonclient-linux: df wrote $_ngot rows for the $_nasked mount points it was given; the others are not in this report" >&2
	# Where a filesystem has no inode count at all, GNU df writes "-" for its
	# figures, and such a row is taken out further down. This df writes 0 for
	# each, and "0%": a row that would be graphed, and that a rule in inodes
	# free would turn red, for a filesystem that cannot run out of them.
	[ "$_ninodes" != yes ] || _nrows=$(printf '%s\n' "$_nrows" | awk '$2 != 0')
	[ -n "$_nrows" ] || return 0
	# Send the header BusyBox df prints, not GNU's: the server maps the column
	# names (#1059), the server-side reshape issue #1066 calls for, rather than
	# the client rewriting them for an older server. Disk is "Capacity" either
	# spelling (df_named_header); inode is BusyBox df -i's "Available Capacity",
	# where GNU df -i says "IFree IUse%".
	if [ "$_ninodes" = yes ]; then
		echo "Filesystem Inodes Used Available Capacity Mounted on"
	else
		df_named_header no
	fi
	printf '%s\n' "$_nrows" | df_by_mountpoint
}

# run_df INODEFLAG : emit df -P output (header + rows). With DF_LOCAL_ONLY=no
# the local and remote sets are collected separately, so a wedged remote server
# can neither block nor stale the local data (df -l cannot stat a remote server).
run_df()
{
	DFINODES="$1"
	_nohdr=no; _named=no
	set -- -P
	[ "$DFINODES" = yes ] && set -- "$@" -i

	case $- in
		*f*) DFRESTOREGLOB=no ;;
		*) DFRESTOREGLOB=yes; set -f ;;
	esac
	for t in $EXCLUDES; do
		set -- "$@" -x "$t"
	done
	[ "$DFRESTOREGLOB" = yes ] && set +f

	if [ "$DFLOCALONLY" = yes ]; then
		df_filtered "$@" -l
		_frc=$?
		[ "$_frc" -eq 64 ] || return "$_frc"
		run_df_named "$DFINODES"
		_frc=$?
		[ "$_frc" -eq 65 ] && return 0
		return "$_frc"
	fi

	# Everything that cannot hard-block, in one plain df. -x filters the mount
	# list before df stat()s anything, exactly as -l does, so excluding the
	# hard-blocking types is enough to keep this call safe - and unlike -l it
	# still reports healthy remote filesystems, which is what LOCAL_ONLY=no
	# asks for. The hard-block list decides what needs the sentinel below, not
	# what is visible.
	# The hard-blocking exclusions belong to this call and no other. Adding them
	# to "$@" left them in front of the mount points handed to the guarded
	# probe below, and an exclusion applies to an explicitly named operand too:
	# df processed no filesystem at all, exited nonzero, and every one of those
	# healthy mounts came out unavailable and 100% full. The subshell gets a
	# copy of the positional parameters, so they stay here.
	# Its status is kept: emit_df turns "no output and non-zero" into the
	# failure marker that drives the server yellow, and splitting the
	# collection must not cost that. Returning 0 unconditionally here left a
	# failing df with no rows looking like a healthy empty report -- the same
	# false green the marker exists to prevent, reached from the other side.
	# The noglob switch is set here, not inside the substitution: bash 3.2 and
	# OpenBSD's ksh both refuse a case statement inside a $( ) with
	# "syntax error near unexpected token ;;". This client never runs on those
	# shells, but this block is extracted and run by a test that does.
	case $- in *f*) _pg=no ;; *) _pg=yes; set -f ;; esac
	_plain=$(
		for t in $XYMONCLIENT_FS_REMOTE_HARDBLOCK_TYPES; do
			set -- "$@" -x "$t"
		done
		df_filtered "$@"
	)
	_prc=$?
	[ "$_pg" = yes ] && set +f
	if [ "$_prc" -eq 64 ]; then
		# This df has no -x: the local rows come from run_df_named, and the
		# remote set below is named to df without the exclusions it would
		# refuse. Where it has no -i either, there is no inode report at all.
		_plain=$(run_df_named "$DFINODES")
		_prc=$?
		[ "$_prc" -eq 65 ] && return 0
		# It did not answer. The remote set is not tried after it: that would
		# be a second df left behind for one report, and a second budget.
		[ "$_prc" -eq 124 ] && return 124
		_named=yes
		set -- -P
		[ "$DFINODES" = yes ] && set -- "$@" -i
		# No local row: the remote rows below still need a header over them.
		[ -n "$_plain" ] || _nohdr=yes
	fi
	[ -n "$_plain" ] && printf '%s\n' "$_plain"

	# Remote set: pick the hard-blocking mounts out of /proc/mounts (reading it
	# never blocks), then probe them behind the sentinel. Types are matched by
	# exact set membership rather than a pattern, so "fuse.glusterfs" compares
	# literally. Mount points are \040-decoded, and iterated with IFS=newline
	# so that one containing a space stays a single argument.
	# A type the admin excluded is not collected, guarded or not: its "-x" is in
	# "$@" and would exclude the very mount named beside it, which is the same
	# empty-and-nonzero df as above, reported as unavailable rather than simply
	# left out.
	# From here on the plain df's status is what a caller sees when nothing at
	# all was collected: no local rows, and no remote set to fall back on.
	_rm=$(fs_mounts | awk -F'\t' -v types="$XYMONCLIENT_FS_REMOTE_HARDBLOCK_TYPES" -v excl="$EXCLUDES" '
		BEGIN {
			n = split(types, a, /[ \t]+/); for (i = 1; i <= n; i++) t[a[i]] = 1
			m = split(excl,  b, /[ \t]+/); for (i = 1; i <= m; i++) x[b[i]] = 1
		}
		($1 in t) && !($1 in x) { print $2 }')
	[ -n "$_rm" ] || return $_prc
	[ "${_nohdr:-}" = yes ] && df_named_header "$DFINODES"

	case $- in *f*) _rg=no ;; *) _rg=yes; set -f ;; esac
	_oifs=$IFS; IFS='
'
	# Deliberate split on newline only, so a mount point containing a space
	# stays one argument. set -f above keeps globbing out of it.
	# shellcheck disable=SC2086
	for _m in $_rm; do set -- "$@" "$_m"; done
	_tag=disk; [ "$DFINODES" = yes ] && _tag=inode
	_rout=$(df_sentinel "$_tag" "$@")
	if [ $? -eq 124 ]; then
		# Unavailable: surface each remote mount as a failed (100%) row rather
		# than dropping it, since the server reads an absent filesystem as
		# green. This turns one filesystem red instead of purpling the host.
		#
		# The row names the server. df could not answer, but the mount table
		# still knows which device is behind the mount point, and that is the
		# first thing an operator needs. The sizes are reported as "-": they
		# were not measured, and a number here would be trended as a reading.
		# The capacity stays 100% because that is what turns the column red.
		# The mount list rides the mount-table stream behind an @@ separator:
		# a -v assignment cannot carry newlines on BSD awk (fs_setop makes
		# the same move). A spaced device is re-encoded (\040) to keep the
		# column count. printf, not echo: sh's echo escape-processes a
		# decoded backslash.
		{ fs_mounts; echo '@@'; printf '%s\n' "$_rm"; } | awk -F'\t' '
			$0 == "@@" { rm = 1; next }
			!rm { dev[$2] = ($3 == "" ? "-" : $3); next }
			$0 == "" { next }
			{
				d = ($0 in dev) ? dev[$0] : "-"
				n = split(d, dp, / /)
				if (n > 1) { d = dp[1]; for (j = 2; j <= n; j++) d = d "\\040" dp[j] }
				printf "%s - - - 100%% %s\n", d, $0
			}'
	elif [ "$_named" = yes ]; then
		printf '%s\n' "$_rout" | df_by_mountpoint
	else
		printf '%s\n' "$_rout"
	fi
	IFS=$_oifs
	[ "$_rg" = yes ] && set +f
	return 0
}
# BEGIN SHARED fs_all_excluded (generated by build/mkclientshared.sh from client/shared/fs_all_excluded.sh; edit there)
# fs_all_excluded "TYPE ...": true when the mount list could be read, is not
# empty, and every mount in it has one of the given types. This is how an
# empty report is told from a df that failed: with every type excluded, df has
# nothing to report, and says so by exiting 1 with no output (Linux, OpenBSD)
# or by exiting 0 with no output (FreeBSD, NetBSD) - the first reads as a
# failed collection, the second as nothing at all. Read from fs_mounts, never
# from a second df without the exclusion: that one would stat the very
# filesystems that were left out, a dead remote mount among them.
# A list that cannot be read, or a type this cannot place, answers false, and
# the report stays what it was.
fs_all_excluded() {
	_fae=$(fs_mounts) || return 1
	[ -n "$_fae" ] || return 1
	printf '%s\n' "$_fae" | awk -F'\t' -v excl="$1" '
		BEGIN { n = split(excl, a, /[ \t]+/); for (i = 1; i <= n; i++) x[a[i]] = 1 }
		!($1 in x) { kept = 1 }
		END { exit kept ? 1 : 0 }'
}
# END SHARED fs_all_excluded
# emit_df INODEFLAG LABEL
# Run df (optionally in inode mode) and reproduce the historical sed join.
# The server reads an empty section as nothing to check, so a failed df must
# not pass silently: on any nonzero exit with no output, emit a failure marker (no
# recognisable df header) to drive the server yellow. A nonzero exit that still
# prints mounts (e.g. one unreadable mount) and a clean empty exit 0 (Solaris
# all-ZFS inodes) keep their output unchanged.
emit_df()
{
	DFOUT=`run_df "$1"`
	DFRC=$?
	if [ -z "$DFOUT" ]; then
		# Every mounted filesystem left out by the XYMONCLIENT_FS_* settings is
		# a choice, not a failure, though df exits 1 for it ("no file systems
		# processed"). The disk report says so; the inode report stays empty.
		# With DF_LOCAL_ONLY=yes the hard-blocking remote types count as left
		# out too: df -l does not report them.
		_fex="$EXCLUDES"
		[ "$DFLOCALONLY" = yes ] && _fex="$_fex $XYMONCLIENT_FS_REMOTE_HARDBLOCK_TYPES"
		if fs_all_excluded "$_fex"; then
			[ "$1" = yes ] || echo "$2 report collection failed: every filesystem excluded by the XYMONCLIENT_FS_* settings"
			return
		fi
		[ "$DFRC" -eq 0 ] && return
		echo "xymonclient-linux: df $2 collection failed (status $DFRC) with no output; reporting data as unavailable" >&2
		echo "$2 collection failed: df exited $DFRC with no output"
		return
	fi
	# Inode report ("$1" = yes) only: drop filesystems with no inode limit. df
	# prints "-" in the IUse% column (field 5) for them (btrfs, zfs, 9p, many
	# fuse); they can never run out of inodes, so the row is noise and may carry
	# bogus counts (e.g. a negative IUsed on 9p). The header (NR==1) is kept; for
	# the disk report the awk is a pass-through. (awk is already required above,
	# so this adds no new dependency.)
	printf '%s\n' "$DFOUT" | sed -e '/^[^ 	][^ 	]*$/{
N
s/[ 	]*\n[ 	]*/ /
}' -e "s&^rootfs&${ROOTFS:-rootfs}&" \
	| awk -v ino="$1" 'NR == 1 || ino != "yes" || $5 != "-"'
}
# df may name the root filesystem "rootfs" where /dev/root is a link to the
# device it is on; the row then takes that device's name. Where there is no
# such link, readlink -m answers with the path it was given, and the row keeps
# the name df gave it: "/dev/root" would name a device the host does not have,
# for a row that need not be the root filesystem at all -- on WSL2 it is the
# initramfs mounted on /init. Empty where readlink has no -m, as on BusyBox,
# and the row keeps its name there too. Substituting nothing took the device
# column out of the row and moved every figure one column to the left.
ROOTFS=`readlink -m /dev/root 2>/dev/null`
[ "$ROOTFS" = /dev/root ] && ROOTFS=
emit_df no Disk
echo "[inode]"
emit_df yes Inode
echo "[mount]"
mount
echo "[free]"
free
echo "[ifconfig]"
/sbin/ifconfig 2>/dev/null
echo "[route]"
netstat -rn
echo "[netstat]"
# BusyBox netstat has no -s; the section is then empty, without its usage
# text in the client's log at every run. Anything else netstat says is kept.
{ _nserr=$(netstat -s 2>&1 >&3 3>&-); } 3>&1
opt_refused netstat "$_nserr" || [ -z "$_nserr" ] || printf '%s\n' "$_nserr" >&2
echo "[ports]"
# For some reason, the option for Wide/unTrimmed display of IPs
# changed in netstat versions and no one provided backwards compat,
# so exactly ONE of these should work successfully:
netstat -antuW 2>/dev/null
netstat -antuT 2>/dev/null
echo "[ifstat]"
/sbin/ifconfig 2>/dev/null
# Report mdstat data if it exists
if test -r /proc/mdstat; then echo "[mdstat]"; cat /proc/mdstat; fi
echo "[ps]"
# BusyBox ps takes none of these options and says so without listing anything:
# its own listing is sent then, "ww" because one "w" stops at 132 columns on
# some builds. It heads the command column "COMMAND", and the server finds
# that column by the word "CMD" and where it starts, so the heading is
# rewritten in place. A ps that fails otherwise says so as before.
# "exec": a shell that forks for the substitution is in the listing a second
# time, one process more of this script than there is.
{ _pserr=$(exec ps -Aww f -o pid,ppid,user,start,state,pri,pcpu,time:12,pmem,rsz:10,vsz:10,cmd 2>&1 >&3 3>&-); } 3>&1
if opt_refused ps "$_pserr"; then
	ps ww | sed -e '1s/COMMAND/CMD/'
elif [ -n "$_pserr" ]; then
	printf '%s\n' "$_pserr" >&2
fi
if command -v dpkg >/dev/null 2>&1; then
	echo "[dpkg]"
	COLUMNS=200 dpkg -l | awk '/^..  / { print $1 " " $2 " " $3 }'
fi

# $TOP must be set, the install utility should do that for us if it exists.
if test "$TOP" != ""
then
    if test -x "$TOP"
    then
	echo "[nproc]"
	nproc --all 2>/dev/null
        echo "[top]"
	export CPULOOP ; CPULOOP=1 ;
	$TOP -b -n 1 
	# Some top versions do not finish off the last line of output
	echo ""
    fi
fi

# vmstat
# Detached: the sample takes its whole interval, and the next run reports it.
# A collector ended before that -- the launcher stopped, the host went down --
# is killed, so it exits non-zero: its file is removed, not reported, while one
# that reached its sample exits zero and is published. Keying on the collector's
# exit, not on whether this shell caught the signal, is what keeps that right
# when one stop signals the collector and this shell at once. The trap lets the
# shell outlive the signal to do it, and the signal
# is ignored before rm runs: a stop often signals twice, and the second one
# would end rm with the file still there. "15", not "TERM", for the Bourne
# shells that take numbers only.
nohup sh -c "trap : 15; if vmstat 300 2 1>$XYMONTMP/xymon_vmstat.$MACHINEDOTS.$$ 2>&1; then mv $XYMONTMP/xymon_vmstat.$MACHINEDOTS.$$ $XYMONTMP/xymon_vmstat.$MACHINEDOTS; else trap '' 15; rm -f $XYMONTMP/xymon_vmstat.$MACHINEDOTS.$$; fi" </dev/null >/dev/null 2>&1 &
sleep 5
if test -f $XYMONTMP/xymon_vmstat.$MACHINEDOTS; then echo "[vmstat]"; cat $XYMONTMP/xymon_vmstat.$MACHINEDOTS; rm -f $XYMONTMP/xymon_vmstat.$MACHINEDOTS; fi

exit
