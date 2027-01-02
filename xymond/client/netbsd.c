/*----------------------------------------------------------------------------*/
/* Xymon message daemon.                                                      */
/*                                                                            */
/* Client backend module for NetBSD                                           */
/*                                                                            */
/* Copyright (C) 2005-2011 Henrik Storner <henrik@hswn.dk>                    */
/*                                                                            */
/* This program is released under the GNU General Public License (GPL),       */
/* version 2. See the file "COPYING" for details.                             */
/*                                                                            */
/*----------------------------------------------------------------------------*/

static char netbsd_rcsid[] = "$Id$";

void handle_netbsd_client(char *hostname, char *clienttype, enum ostype_t os, 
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
	char *msgsstr;
	char *netstatstr;
	char *ifstatstr;
	char *portsstr;
	char *vmstatstr;
	char *vmstatsstr;
	char *sysctlstr;

	char *p;
	int memdone = 0;
	char memwhy[512];

	char fromline[1024];

	snprintf(fromline, sizeof(fromline), "\nStatus message received from %s\n", sender);

	memwhy[0] = '\0';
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
	msgsstr = getdata("msgs");
	netstatstr = getdata("netstat");
	ifstatstr = getdata("ifstat");
	portsstr = getdata("ports");
	vmstatstr = getdata("vmstat");
	vmstatsstr = getdata("vmstat-s");
	sysctlstr = getdata("sysctl");

	unix_cpu_report(hostname, clienttype, os, hinfo, fromline, timestr, uptimestr, clockstr, msgcachestr, 
			whostr, 0, psstr, 0, topstr);
	/* "Available": the client has always passed df -P, which POSIX heads that
	   way. The "Avail" asked for until 4.3.31 never matched anything, and no
	   alternative is listed because no older spelling was ever sent. */
	unix_disk_report(hostname, clienttype, os, hinfo, fromline, timestr, "Available", "Capacity", "Mounted", dfstr);
	unix_inode_report(hostname, clienttype, os, hinfo, fromline, timestr, "ifree|iAvail", "iused", "%iused|%iCap", "Mounted", inodestr);
	unix_procs_report(hostname, clienttype, os, hinfo, fromline, timestr, "COMMAND", NULL, psstr);
	unix_ports_report(hostname, clienttype, os, hinfo, fromline, timestr, 3, 4, 5, portsstr);

	msgs_report(hostname, clienttype, os, hinfo, fromline, timestr, msgsstr);
	file_report(hostname, clienttype, os, hinfo, fromline, timestr);
	linecount_report(hostname, clienttype, os, hinfo, fromline, timestr);
	deltacount_report(hostname, clienttype, os, hinfo, fromline, timestr);

	unix_netstat_report(hostname, clienttype, os, hinfo, fromline, timestr, netstatstr);
	unix_ifstat_report(hostname, clienttype, os, hinfo, fromline, timestr, ifstatstr);
	unix_vmstat_report(hostname, clienttype, os, hinfo, fromline, timestr, vmstatstr);

	/*
	 * Memory from the tools' own output (#1066): [vmstat-s] is "vmstat -s",
	 * [sysctl] is "sysctl hw.physmem64". [meminfo] is what a client sent
	 * before, the output of its netbsd-meminfo helper; it is read when those
	 * two are missing, or give a figure that is impossible.
	 * hw.physmem64, not "pages managed": that leaves out what the kernel keeps
	 * for itself, and the helper's Total: is physmem too.
	 *
	 * Actual/Virtual is the memory in use without the page cache, which NetBSD
	 * fills free memory with: all of it but the free, file and executable
	 * pages. Without it Real/Physical sits near 100% on any host that has run
	 * for a while.
	 */
	if (vmstatsstr) {
		long long pagesize = vmstat_s_value(vmstatsstr, "bytes per page");
		long long pagesfree = vmstat_s_value(vmstatsstr, "pages free");
		long long filepages = vmstat_s_value(vmstatsstr, "cached file pages");
		long long execpages = vmstat_s_value(vmstatsstr, "cached executable pages");
		long long swappages = vmstat_s_value(vmstatsstr, "swap pages");
		long long swapinuse = vmstat_s_value(vmstatsstr, "swap pages in use");
		long long physmem = (sysctlstr ? sysctl_value(sysctlstr, "hw.physmem64") : -1);

		/*
		 * Each row from its own figures, and only from figures that can
		 * be true: no more free and cached pages than physical memory
		 * holds, no more swap in use than there is. Each count is checked
		 * against what the ones before it leave, so that neither the check
		 * nor any product below can overflow. Real/Physical needs the page
		 * size, the free pages and the memory size; without it there is
		 * no row at all. Actual/Virtual and Swap/Page are left out alone
		 * when their own figures are missing, and the status says so.
		 */
		if ((pagesize > 0) && (physmem > 0) && (pagesfree >= 0) && (pagesfree <= physmem / pagesize)) {
			long long mb = 1024*1024;
			long long total = physmem / mb;
			long actused = -1, swaptotal = -1, swapused = -1;

			if ((filepages >= 0) && (execpages >= 0) &&
			    (filepages <= physmem / pagesize - pagesfree) &&
			    (execpages <= physmem / pagesize - pagesfree - filepages)) {
				actused = total - ((pagesfree + filepages + execpages) * pagesize) / mb;
			}
			else if ((filepages >= 0) && (execpages >= 0)) {
				snprintf(memwhy, sizeof(memwhy), "more free and cached pages in [vmstat-s] than memory: no Actual/Virtual row");
			}
			else {
				snprintf(memwhy, sizeof(memwhy), "[vmstat-s] has no readable line %s: no Actual/Virtual row",
					 (filepages < 0) ? "\"cached file pages\"" : "\"cached executable pages\"");
			}

			if ((swappages >= 0) && (swapinuse >= 0) && (swappages <= LLONG_MAX / pagesize) && (swapinuse <= swappages)) {
				swaptotal = (swappages * pagesize) / mb;
				swapused = (swapinuse * pagesize) / mb;
			}
			else {
				snprintf(memwhy + strlen(memwhy), sizeof(memwhy) - strlen(memwhy), "%s%s", (*memwhy ? "; " : ""),
					 ((swappages >= 0) && (swapinuse >= 0)) ?
					 "more swap in use in [vmstat-s] than there is: no Swap/Page row" :
					 ((swappages < 0) ? "[vmstat-s] has no readable line \"swap pages\": no Swap/Page row" :
					  "[vmstat-s] has no readable line \"swap pages in use\": no Swap/Page row"));
			}

			/* A client that still sends [meminfo] with incomplete native
			   sections is read from [meminfo], as before. */
			if (!*memwhy || !meminfostr) {
				unix_memory_report_noted(hostname, clienttype, os, hinfo, fromline, timestr,
					   total, total - (pagesfree * pagesize) / mb,
					   total, actused, swaptotal, swapused,
					   (*memwhy ? memwhy : NULL));
				memdone = 1;
			}
		}
		else {
			/* No row can be computed: say what was not found, or that
			   the figures cannot be true, for when there is no [meminfo]
			   to go back to. */
			if (pagesize <= 0)
				snprintf(memwhy, sizeof(memwhy), "[vmstat-s] has no readable line \"bytes per page\"");
			if (pagesfree < 0)
				snprintf(memwhy + strlen(memwhy), sizeof(memwhy) - strlen(memwhy), "%s%s", (*memwhy ? "; " : ""),
					 "[vmstat-s] has no readable line \"pages free\"");
			if (physmem <= 0)
				snprintf(memwhy + strlen(memwhy), sizeof(memwhy) - strlen(memwhy), "%s%s", (*memwhy ? "; " : ""),
					 "[sysctl] has no hw.physmem64");
			if (!*memwhy)
				snprintf(memwhy, sizeof(memwhy), "more free pages in [vmstat-s] than memory: the figures cannot be true");
		}
	}
	else if (sysctlstr) {
		snprintf(memwhy, sizeof(memwhy), "[sysctl] came without [vmstat-s]");
	}

	if (!memdone && meminfostr) {
		unsigned long memphystotal, memphysfree, memphysused;
		unsigned long memswaptotal, memswapfree, memswapused;
		int found = 0;

		memphystotal = memphysfree = memphysused = 0;
		memswaptotal = memswapfree = memswapused = 0;

		p = strstr(meminfostr, "Total:"); if (p) { memphystotal = atol(p+6); found++; }
		p = strstr(meminfostr, "Free:");  if (p) { memphysfree  = atol(p+5); found++; }
		memphysused = memphystotal - memphysfree;
		p = strstr(meminfostr, "Swaptotal:"); if (p) { memswaptotal = atol(p+10); found++; }
		p = strstr(meminfostr, "Swapused:");  if (p) { memswapused  = atol(p+9); found++; }
		memswapfree = memswaptotal - memswapused;

		if (found == 4) {
			unix_memory_report(hostname, clienttype, os, hinfo, fromline, timestr,
				   memphystotal, memphysused, -1, -1, memswaptotal, memswapused);
		}
	}
	else if (!memdone && *memwhy) {
		unix_memory_unreadable(hostname, hinfo, fromline, timestr, memwhy);
	}

	splitmsg_done();
}

