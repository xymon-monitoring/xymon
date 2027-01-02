/*----------------------------------------------------------------------------*/
/* Xymon message daemon.                                                      */
/*                                                                            */
/* Client backend module for FreeBSD                                          */
/*                                                                            */
/* Copyright (C) 2005-2011 Henrik Storner <henrik@hswn.dk>                    */
/*                                                                            */
/* This program is released under the GNU General Public License (GPL),       */
/* version 2. See the file "COPYING" for details.                             */
/*                                                                            */
/*----------------------------------------------------------------------------*/

static char freebsd_rcsid[] = "$Id$";

void handle_freebsd_client(char *hostname, char *clienttype, enum ostype_t os, 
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
	char *meminfostr;
	char *swapinfostr;
	char *vmtotalstr;
	char *sysctlstr;
	char *msgsstr;
	char *netstatstr;
	char *ifstatstr;
	char *portsstr;
	char *vmstatstr;
	char *diskstatsstr;

	char *p;
	char fromline[1024];

	unsigned long memphystotal = 0, memphysfree = 0, memphysused = 0, memphysactual = -1;
	unsigned long memswaptotal = 0, memswapfree = 0, memswapused = 0;
	int found = 0, havefree = 0;
	int swapbad = 0;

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
	meminfostr = getdata("meminfo");
	swapinfostr = getdata("swapinfo");
	msgsstr = getdata("msgs");
	netstatstr = getdata("netstat");
	ifstatstr = getdata("ifstat");
	portsstr = getdata("ports");
	vmstatstr = getdata("vmstat");
	diskstatsstr = getdata("diskstats");
	vmtotalstr = getdata("vmtotal");
	sysctlstr = getdata("sysctl");

	unix_cpu_report(hostname, clienttype, os, hinfo, fromline, timestr, uptimestr, clockstr, msgcachestr, 
			whostr, 0, psstr, 0, topstr);
	unix_disk_report(hostname, clienttype, os, hinfo, fromline, timestr, "Avail", "Capacity", "Mounted", dfstr);
	unix_inode_report(hostname, clienttype, os, hinfo, fromline, timestr, "ifree", "iused", "%iused", "Mounted", inodestr);
	unix_procs_report(hostname, clienttype, os, hinfo, fromline, timestr, "COMMAND", NULL, psstr);
	unix_ports_report(hostname, clienttype, os, hinfo, fromline, timestr, 3, 4, 5, portsstr);

	msgs_report(hostname, clienttype, os, hinfo, fromline, timestr, msgsstr);
	file_report(hostname, clienttype, os, hinfo, fromline, timestr);
	linecount_report(hostname, clienttype, os, hinfo, fromline, timestr);
	deltacount_report(hostname, clienttype, os, hinfo, fromline, timestr);

	unix_netstat_report(hostname, clienttype, os, hinfo, fromline, timestr, netstatstr);
	unix_ifstat_report(hostname, clienttype, os, hinfo, fromline, timestr, ifstatstr);
	unix_vmstat_report(hostname, clienttype, os, hinfo, fromline, timestr, vmstatstr);
	unix_diskstats_report(hostname, clienttype, os, hinfo, fromline, timestr, diskstatsstr);

	/*
	 * The total from the tool's own output (#1066): [sysctl] is
	 * "sysctl hw.physmem". Free memory comes from [vmtotal] and swap from
	 * [swapinfo], both as their tools print them. [meminfo] is what a
	 * client sent before, the output of its freebsd-meminfo helper; it is
	 * read when [sysctl] or [vmtotal] is missing.
	 */
	if (sysctlstr) {
		long long physmem = sysctl_value(sysctlstr, "hw.physmem");

		if (physmem > 0) { memphystotal = physmem / (1024*1024); found++; }
	}

	if (meminfostr) {
		if (!found) { p = strstr(meminfostr, "Total:"); if (p) { memphystotal = atol(p+6); found++; } }
		p = strstr(meminfostr, "Actual:"); if (p) memphysactual = atol(p+7);
	}

	if (vmtotalstr) {
		p = strstr(vmtotalstr, "\nFree Memory Pages:");
		if (p) {
			memphysfree = atol(p + 19)/1024;
			memphysused = memphystotal - memphysfree;
			found++; havefree = 1;
		} else {
			p = strstr(vmtotalstr, "\nFree Memory:");
			if (p) {
				memphysfree = atol(p + 13)/1024;
				memphysused = memphystotal - memphysfree;
				found++; havefree = 1;
			}
		}
	}

	if ((found == 1) && meminfostr) {
		p = strstr(meminfostr, "Free:");  if (p) { memphysfree  = atol(p+5); found++; havefree = 1; }
		memphysused = memphystotal - memphysfree;
	}

	if (swapinfostr) {
		found++;
		p = strchr(swapinfostr, '\n'); /* Skip the header line */
		while (p) {
			long stot, sused, sfree;
			char *bol;
				
			bol = p+1;
			p = strchr(bol, '\n'); if (p) *p = '\0';

			/* With more than one device, swapinfo ends with a line of
			   totals (pstat(8)): counting it too would double the swap. */
			if (strncmp(bol, "Total", 5) == 0) {
				/* skipped */
			}
			else if (sscanf(bol, "%*s %ld %ld %ld", &stot, &sused, &sfree) == 3) {
				memswaptotal += stot;
				memswapused += sused;
				memswapfree += sfree;
			}
			else if (bol[strspn(bol, " \t")] != '\0') {
				swapbad++;
			}

			if (p) *p = '\n';
		}

		memswaptotal /= 1024; memswapused /= 1024; memswapfree /= 1024;
	}

	/* A total and free memory, or nothing: a total and swap alone would show
	   0 used. With [meminfo] gone, [vmtotal] is the only source of free. */
	if ((found >= 2) && (memphystotal > 0) && havefree) {
		/* Swap only from what [swapinfo] says. With no swap configured it
		   prints its header alone: that is 0 of 0, and shown. Without the
		   section, or with a line it cannot read, swap is not known: no
		   Swap/Page row, and the status says why, rather than 0 of 0. */
		char memwhy[128];
		long swaptotal = memswaptotal, swapused = memswapused;

		memwhy[0] = '\0';
		if (!swapinfostr)
			snprintf(memwhy, sizeof(memwhy), "no [swapinfo] section: no Swap/Page row");
		else if (swapbad)
			snprintf(memwhy, sizeof(memwhy), "[swapinfo] has a line that cannot be read: no Swap/Page row");
		if (*memwhy) swaptotal = swapused = -1;

		unix_memory_report_noted(hostname, clienttype, os, hinfo, fromline, timestr,
			   memphystotal, memphysused, memphystotal, memphysactual, swaptotal, swapused,
			   (*memwhy ? memwhy : NULL));
	}
	else if (!meminfostr && (sysctlstr || vmtotalstr)) {
		/* An upgraded client sends no [meminfo] to go back to: say what
		   was not found, instead of no memory status at all. */
		char memwhy[256];

		memwhy[0] = '\0';
		if (memphystotal <= 0)
			snprintf(memwhy, sizeof(memwhy), "%s", (sysctlstr ? "[sysctl] has no hw.physmem" : "no [sysctl] section: hw.physmem not found"));
		if (!havefree)
			snprintf(memwhy + strlen(memwhy), sizeof(memwhy) - strlen(memwhy), "%s%s", (*memwhy ? "; " : ""),
				 (vmtotalstr ? "[vmtotal] has no \"Free Memory\" line" : "no [vmtotal] section: free memory not found"));
		unix_memory_unreadable(hostname, hinfo, fromline, timestr, memwhy);
	}

	splitmsg_done();
}

