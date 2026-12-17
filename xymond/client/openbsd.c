/*----------------------------------------------------------------------------*/
/* Xymon message daemon.                                                      */
/*                                                                            */
/* Client backend module for OpenBSD                                          */
/*                                                                            */
/* Copyright (C) 2005-2011 Henrik Storner <henrik@hswn.dk>                    */
/*                                                                            */
/* This program is released under the GNU General Public License (GPL),       */
/* version 2. See the file "COPYING" for details.                             */
/*                                                                            */
/*----------------------------------------------------------------------------*/

static char openbsd_rcsid[] = "$Id$";

void handle_openbsd_client(char *hostname, char *clienttype, enum ostype_t os,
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
	char fromline[1024];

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
	msgsstr = getdata("msgs");
	netstatstr = getdata("netstat");
	ifstatstr = getdata("ifstat");
	portsstr = getdata("ports");
	vmstatstr = getdata("vmstat");
	vmstatsstr = getdata("vmstat-s");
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

	/*
	 * Memory from the tools' own output (#1066): [vmstat-s] is "vmstat -s",
	 * [sysctl] is "sysctl hw.physmem". Preferred over [meminfo], the output of
	 * the openbsd-meminfo helper, which a client keeps sending for older
	 * servers; back to [meminfo] when a figure is missing or impossible.
	 * hw.physmem, not "pages managed": that leaves out what the kernel keeps
	 * for itself.
	 */
	if (vmstatsstr) {
		long long pagesize = vmstat_s_value(vmstatsstr, "bytes per page");
		long long pagesfree = vmstat_s_value(vmstatsstr, "pages free");
		long long swappages = vmstat_s_value(vmstatsstr, "swap pages");
		long long swapinuse = vmstat_s_value(vmstatsstr, "swap pages in use");
		long long physmem = (sysctlstr ? sysctl_value(sysctlstr, "hw.physmem") : -1);

		/* Only figures that can be true: no more free pages than physical
		   memory holds, no more swap in use than there is; that also keeps
		   every product below in range. */
		if ((pagesize > 0) && (physmem > 0) && (pagesfree >= 0) && (swappages >= 0) && (swapinuse >= 0) &&
		    (pagesfree <= physmem / pagesize) && (swappages <= LLONG_MAX / pagesize) && (swapinuse <= swappages)) {
			long long mb = 1024*1024;
			long long total = physmem / mb;

			unix_memory_report(hostname, clienttype, os, hinfo, fromline, timestr,
				   total, total - (pagesfree * pagesize) / mb,
				   -1, -1,
				   (swappages * pagesize) / mb, (swapinuse * pagesize) / mb);
			memdone = 1;
		}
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
				   memphystotal, memphysused, 
				   -1, -1, 
				   memswaptotal, memswapused);
		}
	}

	splitmsg_done();
}

