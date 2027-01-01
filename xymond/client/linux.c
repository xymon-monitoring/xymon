/*----------------------------------------------------------------------------*/
/* Xymon message daemon.                                                      */
/*                                                                            */
/* Client backend module for Linux                                            */
/*                                                                            */
/* Copyright (C) 2005-2011 Henrik Storner <henrik@hswn.dk>                    */
/*                                                                            */
/* This program is released under the GNU General Public License (GPL),       */
/* version 2. See the file "COPYING" for details.                             */
/*                                                                            */
/*----------------------------------------------------------------------------*/

static char linux_rcsid[] = "$Id$";

/*
 * Whether the line SECTION starts with, a header, holds WORD. As a column
 * name of its own, in any case, which is how selectcolumn() finds a df
 * column; or, with anywhere set, anywhere in the line, which is how
 * unix_procs_report() finds a ps heading.
 */
static int linux_hdr_has(char *section, char *word, int anywhere)
{
	char *eol, *p;
	size_t n = strlen(word);

	if (!section) return 0;
	eol = section + strcspn(section, "\r\n");

	if (anywhere) {
		p = strstr(section, word);
		return (p && (p < eol));
	}

	p = section;
	while (p < eol) {
		char *tokend;

		p += strspn(p, " \t");
		tokend = p + strcspn(p, " \t\r\n");
		if (((size_t)(tokend - p) == n) && (strncasecmp(p, word, n) == 0)) return 1;
		p = tokend;
	}

	return 0;
}

/*
 * Whether an inode report is headed as BusyBox df -i heads it: a column
 * "Inodes" and none of GNU's "IUsed", "IFree" and "IUse%". Asked of the
 * header, which is the first line that names a "Mounted" column and not
 * always the first line: df may have said something before it, and
 * unix_inode_report() reads on until it finds its columns.
 */
static int linux_inode_is_busybox(char *inodestr)
{
	char *line = inodestr;

	while (line && *line) {
		if (linux_hdr_has(line, "Mounted", 0)) {
			return (linux_hdr_has(line, "Inodes", 0) && !linux_hdr_has(line, "IUsed", 0) &&
				!linux_hdr_has(line, "IFree", 0) && !linux_hdr_has(line, "IUse%", 0));
		}
		line = strchr(line, '\n');
		if (line) line++;
	}

	return 0;
}

/*
 * df without -P wraps a row whose device name is wider than its column: the
 * name alone on one line, the figures on the next, which then starts with a
 * blank. BusyBox df does, and GNU df did. The reports are read a line at a
 * time and a column at a time, so neither half had a mount-point column and
 * the filesystem was left out, unchecked and unsaid. The shipped client asks
 * for -P and sends no such rows; a client that calls plain df does.
 *
 * Returns a copy with each such pair on one line, for the caller to free.
 * Only that shape is joined: a one-word line followed by a line that starts
 * with a blank and then with a figure, digits alone or the "-" df writes for
 * one it does not have. A line that goes on with anything else is a row of
 * its own, or the header, whatever stands above it; so a row wrapped by
 * "df -T", whose second line starts with the type, is not joined, nor one
 * by "df -h", whose figures carry a unit.
 *
 * Here and not in unix_disk_report(): the other handlers' reports are read
 * as they were.
 */
static char *linux_df_unwrap(char *dfstr)
{
	char *result, *out, *bol, *nl;

	if (!dfstr) return NULL;

	result = out = (char *)malloc(strlen(dfstr) + 1);
	bol = dfstr;
	while (*bol) {
		size_t len;

		nl = strchr(bol, '\n');
		len = (nl ? (size_t)(nl - bol) : strlen(bol));
		memcpy(out, bol, len); out += len;
		if (!nl) break;

		if ((len > 0) && (strcspn(bol, " \t\n") == len) &&
		    ((*(nl+1) == ' ') || (*(nl+1) == '\t'))) {
			char *next = nl + 1 + strspn(nl+1, " \t");
			size_t toklen = strcspn(next, " \t\r\n");

			if ((toklen > 0) &&
			    ((strspn(next, "0123456789") == toklen) || ((toklen == 1) && (*next == '-')))) {
				/*
				 * The rest of that line goes with it, whatever it is:
				 * looked at again, a line of one figure would be taken
				 * for a name, and joined to the line after it.
				 */
				*out++ = ' ';
				nl = strchr(next, '\n');
				len = (nl ? (size_t)(nl - next) : strlen(next));
				memcpy(out, next, len); out += len;
				if (!nl) break;
				*out++ = '\n';
				bol = nl + 1;
				continue;
			}
		}

		*out++ = '\n';
		bol = nl + 1;
	}
	*out = '\0';

	return result;
}

void handle_linux_client(char *hostname, char *clienttype, enum ostype_t os, 
			 void *hinfo, char *sender, time_t timestamp,
			 char *clientdata)
{
	char *timestr;
	char *uptimestr;
	char *clockstr;
	char *msgcachestr;
	char *whostr;
	char *psstr;
	char *topstr;
	char *dfstr;
	char *inodestr;
	char *freestr;
	char *meminfostr;
	char *msgsstr;
	char *netstatstr;
	char *vmstatstr;
	char *ifstatstr;
	char *netdevstr;
	char *portsstr;
	char *mdstatstr;
	char *diskstatsstr;

	char fromline[1024];
	int memreported = 0;

	snprintf(fromline, sizeof(fromline), "\nStatus message received from %s\n", sender);

	splitmsg(clientdata);

	timestr = getdata("date");
	uptimestr = getdata("uptime");
	clockstr = getdata("clock");
	msgcachestr = getdata("msgcache");
	whostr = getdata("who");
	psstr = getdata("ps");
	topstr = getdata("top");
	dfstr = getdata("df");
	inodestr = getdata("inode");
	freestr = getdata("free");
	meminfostr = getdata("meminfo");
	msgsstr = getdata("msgs");
	netstatstr = getdata("netstat");
	ifstatstr = getdata("ifstat");
	netdevstr = getdata("netdev");
	vmstatstr = getdata("vmstat");
	portsstr = getdata("ports");
	mdstatstr = getdata("mdstat");
	diskstatsstr = getdata("diskstats");

	unix_cpu_report(hostname, clienttype, os, hinfo, fromline, timestr, uptimestr, clockstr, msgcachestr, 
			whostr, 0, psstr, 0, topstr);
	/*
	 * The shipped client sends "df -P" and its own "ps -o ... cmd". A client
	 * that calls plain df and ps on a host where they are BusyBox's, as on
	 * OpenWrt, sends what they print: "Use%" where -P says "Capacity", and
	 * "COMMAND" for "CMD". Both mean the same column, so both are taken.
	 */
	dfstr = linux_df_unwrap(dfstr);
	inodestr = linux_df_unwrap(inodestr);
	unix_disk_report(hostname, clienttype, os, hinfo, fromline, timestr, "Available", "Capacity|Use%", "Mounted", dfstr);
	/*
	 * GNU df -i heads its columns "IUsed", "IFree" and "IUse%", with or without
	 * -P. BusyBox df -i heads them as it does the blocks, "Used", "Available"
	 * and "Use%" or "Capacity", after a column it calls "Inodes". That column
	 * is what tells its inode report from a block report sent in this section
	 * by mistake, which stays refused. Its names are asked for only where the
	 * header has "Inodes" and none of GNU's "IUsed", "IFree" and "IUse%": a GNU
	 * report short of one of its columns is still told which one. The server
	 * reads the used column too now, to reshape the report (#1066).
	 */
	if (linux_inode_is_busybox(inodestr)) {
		/*
		 * Named here and not in the call: tests/client/fs-filter-common.sh
		 * reads the shipped client's column names off the one call that
		 * spells them out, which is the other one.
		 */
		char *bbfree = "Available", *bbused = "Used", *bbuse = "Capacity|Use%", *bbmount = "Mounted";

		unix_inode_report(hostname, clienttype, os, hinfo, fromline, timestr, bbfree, bbused, bbuse, bbmount, inodestr);
	}
	else
		unix_inode_report(hostname, clienttype, os, hinfo, fromline, timestr, "IFree", "IUsed", "IUse%", "Mounted", inodestr);
	if (dfstr) xfree(dfstr);
	if (inodestr) xfree(inodestr);
	/*
	 * "COMMAND" is taken only where the header has no "CMD". With both, as
	 * "ps -eo pid,comm,cmd" prints them, the column is "CMD", as it always
	 * was: the earlier of two headings is what unix_procs_report() would
	 * take, and that is "COMMAND" there.
	 */
	unix_procs_report(hostname, clienttype, os, hinfo, fromline, timestr, "CMD",
			  (linux_hdr_has(psstr, "CMD", 1) ? NULL : "COMMAND"), psstr);
	unix_ports_report(hostname, clienttype, os, hinfo, fromline, timestr, 3, 4, 5, portsstr);

	msgs_report(hostname, clienttype, os, hinfo, fromline, timestr, msgsstr);
	file_report(hostname, clienttype, os, hinfo, fromline, timestr);
	linecount_report(hostname, clienttype, os, hinfo, fromline, timestr);
	deltacount_report(hostname, clienttype, os, hinfo, fromline, timestr);

	unix_netstat_report(hostname, clienttype, os, hinfo, fromline, timestr, netstatstr);
	/*
	 * [netdev] is /proc/net/dev, where ifconfig takes its counters from. It
	 * goes first: it is there without ifconfig, and does not vary with its
	 * version. [ifstat] is for a client that sends no [netdev], or an empty
	 * one; only /proc/net/dev's interface lines have a colon, not its heading.
	 */
	if (netdevstr && strchr(netdevstr, ':')) ifstatstr = netdevstr;
	unix_ifstat_report(hostname, clienttype, os, hinfo, fromline, timestr, ifstatstr);
	unix_vmstat_report(hostname, clienttype, os, hinfo, fromline, timestr, vmstatstr);
	unix_diskstats_report(hostname, clienttype, os, hinfo, fromline, timestr, diskstatsstr);

	/*
	 * Sigh. Recent kernels + procps-ng change things up a bit. If 'available' is present
	 * (roughly, 3.14+ and 2.6.27+, but depends on the vendor), then we'll use the inverse of that:
	 * 	(Physical - Available = ACTUALUSED)
	 * Otherwise, it's:
	 *	(Physical Used - (buffers + cached) = ACTUALUSED)
	 * 
	 * See discussions at http://lists.xymon.com/pipermail/xymon/2015-April/041628.html
	 * If the legacy meminfo display is NOT used, we should get the old format still
	 * 
	 */
		
	/*
	 * Prefer raw /proc/meminfo when the client sends it ([meminfo]). Unlike the
	 * "free" command, its columns never shift: Physical used is MemTotal-MemFree
	 * (buff/cache counts as used, as the old "free" reported and thresholds
	 * expect), Actual used is MemTotal-MemAvailable. This avoids the procps-ng
	 * 4.0.1 "used = total - available" change, under which "used + buff/cache"
	 * could exceed total and report over 100%% (issue #1119). An older client,
	 * or a kernel too old for MemAvailable, falls through to the "free" parse.
	 */
	if (meminfostr) {
		char *q;
		long memtotal = -1, memfree = -1, memavail = -1, swaptotal = -1, swapfree = -1;

		if ((q = strstr(meminfostr, "MemTotal:")))     sscanf(q, "MemTotal: %ld", &memtotal);
		if ((q = strstr(meminfostr, "MemFree:")))      sscanf(q, "MemFree: %ld", &memfree);
		if ((q = strstr(meminfostr, "MemAvailable:"))) sscanf(q, "MemAvailable: %ld", &memavail);
		if ((q = strstr(meminfostr, "SwapTotal:")))    sscanf(q, "SwapTotal: %ld", &swaptotal);
		if ((q = strstr(meminfostr, "SwapFree:")))     sscanf(q, "SwapFree: %ld", &swapfree);

		if (memtotal >= 0 && memfree >= 0 && memavail >= 0) {
			long memswaptotal = -1, memswapused = -1;
			long memphysused = (memtotal - memfree) / 1024;
			long memactused  = (memtotal - memavail) / 1024; if (memactused < 0) memactused = 0;
			if (swaptotal >= 0 && swapfree >= 0) {
				memswaptotal = swaptotal / 1024;
				memswapused  = (swaptotal - swapfree) / 1024;
			}
			unix_memory_report(hostname, clienttype, os, hinfo, fromline, timestr,
					   memtotal / 1024, memphysused,
					   memtotal / 1024, memactused,
					   memswaptotal, memswapused);
			memreported = 1;  /* reported; skip the free fallback below */
		}
	}

	/*
	 * Fall back to the cooked "free" parse when /proc/meminfo did not yield a
	 * report: section absent (older client), or present but unusable (empty, or
	 * a kernel too old for MemAvailable). meminfostr cannot carry this: NULL
	 * already means "no [meminfo]", and a usable section is non-NULL yet must
	 * skip free -- so a separate flag records whether a report was sent (#1119).
	 */
	if (!memreported && freestr) {
		char *p;
		long memphystotal, memphysused, memphysfree,
		     memacttotal, memactused, memactfree,
		     memswaptotal, memswapused, memswapfree;

		memphystotal = memswaptotal = memphysused = memswapused = memacttotal = memactused = memactfree = -1;

		/* check for old style */
		p = strstr(freestr, "\n-/+ buffers/cache:");
		if (p) {
			p = strstr(freestr, "\nMem:");
			if (p && (sscanf(p, "\nMem: %ld %ld %ld", &memphystotal, &memphysused, &memphysfree) == 3)) {
				memphystotal /= 1024;
				memphysused /= 1024;
				memphysfree /= 1024;
			}
			p = strstr(freestr, "\n-/+ buffers/cache:");
			if (sscanf(p, "\n-/+ buffers/cache: %ld %ld", &memactused, &memactfree) == 2) {
				memacttotal = memphystotal;
				memactused /= 1024;
				memactfree /= 1024;
			}

		}
		/* check for new style */
		else if (strstr(freestr, "available\n")) {
			long shared, buffcache;
			p = strstr(freestr, "\nMem:");
			if (p && (sscanf(p, "\nMem: %ld %ld %ld %ld %ld %ld", &memphystotal, &memphysused, &memphysfree, 
										&shared, &buffcache, &memactfree) == 6)) {
				memphystotal /= 1024;
				memphysused /= 1024;
				memphysfree /= 1024;
				/* Provide a Physical Used value that's compatible with previous thresholds. However, use the */
				/* new 'Available' line as the basis for "Actual Used", since it'll be more accurate. */
				memacttotal = memphystotal;
				memactfree /= 1024;
				memactused = memacttotal - memactfree; if (memactused < 0) memactused = 0;
				/* Physical used = non-free memory (total - free), as the old "free" and
				 * busybox report. The new-procps "used" column is total-available, so the
				 * previous "used + buff/cache" double-counted cache and could exceed total
				 * (#1119); total - free is right for every free/busybox version. */
				memphysused = memphystotal - memphysfree;

			}
		}
		else errprintf(" -> No readable memory data for %s in freestr\n", hostname);

		/* There's always a swap line */
		p = strstr(freestr, "\nSwap:");
		if (p && (sscanf(p, "\nSwap: %ld %ld %ld", &memswaptotal, &memswapused, &memswapfree) == 3)) {
			memswaptotal /= 1024;
			memswapused /= 1024;
			memswapfree /= 1024;
		}

		unix_memory_report(hostname, clienttype, os, hinfo, fromline, timestr,
				   memphystotal, memphysused, 
				   memacttotal, memactused, 
				   memswaptotal, memswapused);
	}

	if (mdstatstr) {
		char *statcopy, *bol, *eol;
		int color = COL_GREEN;
		char *mdname = NULL, *mdstatus = NULL;
		int mddevices = 0, mdactive = 0, recovering = 0;
		strbuffer_t *alerttext = newstrbuffer(0);
		char msgline[1024];
		char *summary = NULL;
		int arraycount = 0;

		statcopy = (char *)malloc(strlen(mdstatstr) + 10);
		sprintf(statcopy, "%s\nmd999\n", mdstatstr);

		bol = statcopy;
		while (bol) {
			eol = strchr(bol, '\n'); if (eol) *eol = '\0';

			if ((strncmp(bol, "md", 2) == 0) && (isdigit(*(bol+2)))) {
				char *tok;

				if (mdname && (mddevices >= 0) && (mdactive >= 0)) {
					int onecolor = COL_GREEN;

					/* Got a full md device status, flush it before we start on the next one */
					arraycount++;
					if (mddevices != mdactive) {
						if (!recovering) {
							onecolor = COL_RED;
							snprintf(msgline, sizeof(msgline), "&red %s : Disk failure in array : %d devices of %d active\n", mdname, mdactive, mddevices);
							addtobuffer(alerttext, msgline);
							summary = "failure";
						}
						else {
							onecolor = COL_YELLOW;
							snprintf(msgline, sizeof(msgline), "&yellow %s status %s : %d devices of %d active\n", mdname, mdstatus, mdactive, mddevices);
							addtobuffer(alerttext, msgline);
							if (!summary) summary = "recovering";
						}
					}
					else {
						snprintf(msgline, sizeof(msgline), "&green %s : %d devices of %d active\n", mdname, mdactive, mddevices);
						addtobuffer(alerttext, msgline);
					}

					if (onecolor > color) {
						color = onecolor;
					}
				}

				/* First line, holds the name of the array and the active/inactive status */
				mddevices = mdactive = -1; recovering = 0;

				mdname = strtok(bol, " ");
				tok = strtok(NULL, " ");	// Skip the ':'
				mdstatus = strtok(NULL, " ");
			}


			if (mdname && ((mddevices == -1) && (mdactive == -1)) && (strchr(bol, '/'))) {
				char *p = strchr(bol, '/');

				/* Second line: Holds the number of configured/active devices */
				mdactive = atoi(p+1);
				while ((p > bol) && (isdigit(*(p-1)))) p--;
				mddevices = atoi(p);
			}

			if (mdname && (mddevices != mdactive) && strstr(bol, "recovery = ")) {
				/* Third line: Only present during recovery */
				mdstatus = "recovery in progress";
				recovering = 1;
			}

			bol = (eol ? eol+1 : NULL);
		}


		if (arraycount > 0) {
			init_status(color);
			snprintf(msgline, sizeof(msgline), "status %s.raid %s %s - RAID %s\n\n",
				commafy(hostname), colorname(color), 
				(timestr ? timestr : "<No timestamp data>"),
				(summary ? summary : "OK"));
			addtostatus(msgline);
			if (STRBUFLEN(alerttext) > 0) {
				addtostrstatus(alerttext);
				addtostatus("\n\n");
			}
			addtostatus("============================ /proc/mdstat ===========================\n\n");
			addtostatus(mdstatstr);
			finish_status();
		}
	
		xfree(statcopy);
		freestrbuffer(alerttext);
	}

	splitmsg_done();
}

