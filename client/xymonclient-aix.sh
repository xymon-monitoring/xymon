#!/bin/sh
#----------------------------------------------------------------------------#
# AIX client for Xymon                                                       #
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
uname -a
echo "[uptime]"
uptime
echo "[who]"
who
echo "[df]"
# --- filesystem filter (configurable; see xymonclient.cfg.DIST) --------------
# Requires AIX 7.1: "df -T local" below does not exist before it (RELEASENOTES).
# AIX df cannot exclude by type, so excluded types are dropped from its output
# by mount point, via the vfs column of mount(8). Default set, minus
# INCLUDE_TYPES, plus EXCLUDE_TYPES, like the other clients.
: "${XYMONCLIENT_FS_INCLUDE_TYPES=}"
: "${XYMONCLIENT_FS_EXCLUDE_TYPES=}"
# noglob: a configured type like "procf*" stays literal.
case $- in *f*) _restoreglob=no ;; *) _restoreglob=yes; set -f ;; esac
FSEXCL=""
for _t in procfs ahafs namefs autofs cdrfs; do
	for _i in $XYMONCLIENT_FS_INCLUDE_TYPES; do [ "$_t" = "$_i" ] && continue 2; done
	FSEXCL="$FSEXCL $_t"
done
[ "$_restoreglob" = yes ] && set +f
# EXCLUDE_TYPES last: a type in both lists stays excluded.
FSEXCL="$FSEXCL $XYMONCLIENT_FS_EXCLUDE_TYPES"
# The excluded mounts, as "device mountpoint" pairs: an excluded overlay type
# (namefs) can share its mount point with a real filesystem, and only the
# overlay row may go. mount prints two header lines; a local row carries the
# vfs type in column 3, a remote row (leading node column, so column 3 is the
# slash-starting mount point) in column 4, its device rendering as node:path
# in df. The lists reach awk via ENVIRON: -v would apply awk escape processing.
EXCLMP=$(mount | FSEXCL="$FSEXCL" awk '
	BEGIN { n = split(ENVIRON["FSEXCL"], t, " "); for (i = 1; i <= n; i++) T[t[i]] = 1 }
	NR <= 2 { next }
	{ if ($3 ~ /^\//) { vfs = $4; dev = $1 ":" $2; mp = $3 } else { vfs = $3; dev = $1; mp = $2 } }
	vfs in T { print dev " " mp }
')
# XYMONCLIENT_FS_DF_LOCAL_ONLY: defaults to "yes", like the other clients. AIX
# df has no -l, but "-T local" is the same selection and the same cure: a df
# that never touches a remote mount cannot wedge on one. A hard-mounted NFS
# server that stops answering otherwise hangs df here for as long as it takes
# the host to reboot, and the whole client run with it. Set to "no" to report
# remote filesystems too, accepting that risk - AIX has no remote-df sentinel
# to bound it, unlike the Linux, BSD and macOS clients.
DFLOCALONLY="${XYMONCLIENT_FS_DF_LOCAL_ONLY:-yes}"
case "$DFLOCALONLY" in
	yes|no) ;;
	*)
		echo "xymonclient-aix: invalid XYMONCLIENT_FS_DF_LOCAL_ONLY '$DFLOCALONLY', using yes" >&2
		DFLOCALONLY=yes
		;;
esac

# Spelled out per branch, not expanded from a variable: an unquoted expansion
# splits on IFS, and a caller with a non-default IFS would hand df "-T local"
# as one argument.
DFOUT=$(if [ "$DFLOCALONLY" = yes ]; then df -Ik -T local; else df -Ik; fi)
DFRC=$?
# Only the rows of the excluded mounts are taken out. A device name on a line of
# its own, its figures on the next, is one row: looked at together, sent as it
# is. The server joins the two.
# The header is held back until a row survives, so that a report with nothing
# in it carries the marker below and no df header: the server reads a header as
# the shape of a healthy report.
DFROWS=$(printf '%s\n' "$DFOUT" | EXCLMP="$EXCLMP" awk '
	BEGIN { n = split(ENVIRON["EXCLMP"], m, "\n"); for (i = 1; i <= n; i++) M[m[i]] = 1 }
	NR == 1 { hdr = $0; next }
	NF == 1 && name == "" { name = $1; next }
	{
		dev = (name == "") ? $1 : name
		if (!((dev " " $NF) in M)) {
			if (hdr != "") { print hdr; hdr = "" }
			if (name != "") print name
			print
		}
		name = ""
	}
')
# Having nothing to report is never silence: the server reads a filesystem that
# is not there as green, so an empty report has to say which of the two things
# happened - the same choice the other clients make, in the same words.
# Ordered on what df gave back, not on its status: a df that prints rows and
# still exits non-zero - one unreadable mount is enough - would otherwise be
# reported as having produced no output, when what emptied the report was the
# exclude list.
if [ -n "$DFROWS" ]; then
	printf '%s\n' "$DFROWS"
elif [ -n "$DFOUT" ]; then
	echo "Disk report collection failed: every filesystem excluded by the XYMONCLIENT_FS_* settings"
elif [ "$DFRC" -ne 0 ]; then
	echo "xymonclient-aix: df Disk collection failed (status $DFRC) with no output; reporting data as unavailable" >&2
	echo "Disk report collection failed: df exited $DFRC with no output"
fi

echo "[inode]"
# df -v is AIX's native tabular inode report and is on every AIX:
#   Filesystem 512-blocks Used Free %Used Iused Ifree %Iused Mounted on
# so send it as it prints -- the server reads Iused/Ifree/%Iused/Mounted by
# name and reshapes. The System V df -i is not used: its layout is "Mount Dir
# Filesystem iused avail itotal %iused", mount first and device second, which
# the server cannot read by position (it takes the device from column 1 and the
# mount by name). -T local is the local-only guard (df -v stats every
# filesystem, so an open remote mount can hang the run); AIX df has no -l.
if [ "$DFLOCALONLY" = yes ]; then INOOUT=$(df -v -T local); else INOOUT=$(df -v); fi
INORC=$?
# The server joins wrapped rows and leaves out filesystems without inode
# accounting ("-"). It reads an empty section as nothing to check; a df that died
# has to be told apart from that, and only this side knows the exit status. So
# the marker is emitted for no output and a non-zero status, and for nothing else.
if [ -n "$INOOUT" ]; then
	printf '%s\n' "$INOOUT"
elif [ "$INORC" -ne 0 ]; then
	echo "xymonclient-aix: df Inode collection failed (status $INORC) with no output; reporting data as unavailable" >&2
	echo "Inode report collection failed: df exited $INORC with no output"
fi

echo "[mount]"
mount
echo "[realmem]"
lsattr -El sys0 -a realmem
echo "[freemem]"
vmstat 1 2 | tail -1
echo "[swap]"
lsps -s
echo "[ifconfig]"
ifconfig -a
echo "[route]"
netstat -rn
echo "[netstat]"
netstat -s
echo "[ports]"
netstat -an | grep "^tcp"
echo "[ifstat]"
netstat -v
echo "[ps]"
# I think the -f and -l options are ignored with -o, but this works...
ps -A -k -f -l -o pid,ppid,user,stat,pri,pcpu,time,etime,pmem,vsz,args

# $TOP must be set, the install utility should do that for us if it exists.
if test "$TOP" != ""
then
    if test -x "$TOP"
    then
        echo "[top]"
        $TOP -b 20
    fi
fi

# vmstat
nohup sh -c "vmstat 300 1 1>$XYMONTMP/xymon_vmstat.$MACHINEDOTS.$$ 2>&1; mv $XYMONTMP/xymon_vmstat.$MACHINEDOTS.$$ $XYMONTMP/xymon_vmstat.$MACHINEDOTS" </dev/null >/dev/null 2>&1 &
sleep 5
if test -f $XYMONTMP/xymon_vmstat.$MACHINEDOTS; then echo "[vmstat]"; cat $XYMONTMP/xymon_vmstat.$MACHINEDOTS; rm -f $XYMONTMP/xymon_vmstat.$MACHINEDOTS; fi

exit

