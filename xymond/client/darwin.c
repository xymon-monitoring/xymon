/*----------------------------------------------------------------------------*/
/* Xymon message daemon.                                                      */
/*                                                                            */
/* Client backend module for Darwin / Mac OS X                                */
/*                                                                            */
/* Copyright (C) 2005-2011 Henrik Storner <henrik@hswn.dk>                    */
/*                                                                            */
/* This program is released under the GNU General Public License (GPL),       */
/* version 2. See the file "COPYING" for details.                             */
/*                                                                            */
/*----------------------------------------------------------------------------*/

static char darwin_rcsid[] = "$Id$";

/*
 * A page count of vm_stat: the line that starts with LABEL (its colon
 * included, so it is matched whole), then a whole number, the full stop
 * vm_stat ends it with, and nothing else; -1 otherwise, as the readers of
 * readers.c do, so that "x." or "12x." is not read as a number.
 */
static long darwin_pagecount(char *meminfostr, char *label)
{
	size_t l = strlen(label);
	char *ln;

	for (ln = meminfostr; ln && *ln; ln = strchr(ln, '\n'), ln = (ln ? ln+1 : NULL)) {
		char *p;
		long long v;

		if (strncmp(ln, label, l) != 0) continue;
		p = ln + l;
		p += strspn(p, " \t");
		v = line_number(&p);
		if (v < 0) return -1;
		if (*p == '.') p++;
		return (line_ends(p) ? (long)v : -1);
	}
	return -1;
}

/* The page size of vm_stat's heading, "(page size of 16384 bytes)"; -1 if it
   is not there or not a whole number followed by " bytes". */
static long darwin_pagesize(char *meminfostr)
{
	char *p = strstr(meminfostr, "page size of ");
	long long v;

	if (!p) return -1;
	p += strlen("page size of ");
	v = line_number(&p);
	return (((v > 0) && (strncmp(p, " bytes", 6) == 0)) ? (long)v : -1);
}

void handle_darwin_client(char *hostname, char *clienttype, enum ostype_t os, 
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
	/* The section meminfostr was read from: a message about a vm_stat line
	   names it, so it must follow the getdata() that answered. */
	char *meminfosect = "meminfo";
	char *swapusagestr;
	char *msgsstr;
	char *netstatstr;
	char *ifstatstr;
	char *portsstr;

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
	swapusagestr = getdata("swapusage");
	msgsstr = getdata("msgs");
	netstatstr = getdata("netstat");
	ifstatstr = getdata("ifstat");
	portsstr = getdata("ports");

	unix_cpu_report(hostname, clienttype, os, hinfo, fromline, timestr, uptimestr, clockstr, msgcachestr, 
			whostr, 0, psstr, 0, topstr);
	/* Both spellings, deliberately: the client sends "Available" since it
	   moved to df -P in 4.3.31, and "Avail" before that. Dropping "Avail"
	   silently loses every older client, and no test can catch it -- the suite
	   only runs the client it ships with. */
	unix_disk_report(hostname, clienttype, os, hinfo, fromline, timestr, "Avail|Available", "Capacity", "Mounted", dfstr);
	unix_inode_report(hostname, clienttype, os, hinfo, fromline, timestr, "ifree", "iused", "%iused", "Mounted", inodestr);
	unix_procs_report(hostname, clienttype, os, hinfo, fromline, timestr, "COMMAND", NULL, psstr);
	unix_ports_report(hostname, clienttype, os, hinfo, fromline, timestr, 3, 4, 5, portsstr);

	msgs_report(hostname, clienttype, os, hinfo, fromline, timestr, msgsstr);
	file_report(hostname, clienttype, os, hinfo, fromline, timestr);
	linecount_report(hostname, clienttype, os, hinfo, fromline, timestr);
	deltacount_report(hostname, clienttype, os, hinfo, fromline, timestr);

	unix_netstat_report(hostname, clienttype, os, hinfo, fromline, timestr, netstatstr);
	unix_ifstat_report(hostname, clienttype, os, hinfo, fromline, timestr, ifstatstr);
	/* No vmstat on Darwin */

	if (meminfostr) {
		long pgsize = -1;
		long pagesfree, pagesactive, pagesinactive, pagesspeculative, pageswireddown, pagescompressor;
		char *p;

		pgsize = darwin_pagesize(meminfostr);
		if (pgsize > 0) pgsize /= 1024;

		pagesfree        = darwin_pagecount(meminfostr, "Pages free:");
		pagesactive      = darwin_pagecount(meminfostr, "Pages active:");
		pagesinactive    = darwin_pagecount(meminfostr, "Pages inactive:");
		pagesspeculative = darwin_pagecount(meminfostr, "Pages speculative:");
		pageswireddown   = darwin_pagecount(meminfostr, "Pages wired down:");
		pagescompressor  = darwin_pagecount(meminfostr, "Pages occupied by compressor:");

		if ((pgsize > 0) && (pagesfree >= 0) && (pagesactive >= 0) && (pagesinactive >= 0) && (pageswireddown >= 0)) {
			long memphystotal, memphysused, memactused;
			long memswaptotal = -1, memswapused = -1;
			char memwhy[128];

			/* vm_stat before OS X 10.9 prints neither line; the pages are then counted elsewhere */
			if (pagesspeculative < 0) pagesspeculative = 0;
			if (pagescompressor < 0) pagescompressor = 0;

			/*
			 * Real/Physical counts the inactive and speculative pages as used, like
			 * the page cache in the Linux row; Actual/Virtual leaves them out, since
			 * the kernel reclaims them on demand, and keeps the compressor's pages,
			 * which hold live data of processes.
			 */
			memphystotal = (pagesfree+pagesactive+pagesinactive+pagesspeculative+pageswireddown+pagescompressor) * pgsize / 1024;
			memphysused  = (pagesactive+pagesinactive+pagesspeculative+pageswireddown+pagescompressor) * pgsize / 1024;
			memactused   = (pagesactive+pageswireddown+pagescompressor) * pgsize / 1024;

			/* sysctl vm.swapusage: "total = 2048.00M  used = 1536.00M  free = 512.00M  (encrypted)".
			   A client before [swapusage] existed sends none: no Swap/Page
			   row, as before. One that sends it in a form not read here
			   gets no Swap/Page row either, and the status says why. */
			memwhy[0] = '\0';
			if (swapusagestr) {
				double stot, sused;
				char utot, uused;

				p = strstr(swapusagestr, "total =");
				if (p && (sscanf(p, "total = %lf%c used = %lf%c", &stot, &utot, &sused, &uused) == 4) &&
				    (utot == 'M') && (uused == 'M')) {
					memswaptotal = (long)stot;
					memswapused  = (long)sused;
				}
				else {
					snprintf(memwhy, sizeof(memwhy), "[swapusage] cannot be read (total and used in M): no Swap/Page row");
				}
			}

			unix_memory_report_noted(hostname, clienttype, os, hinfo, fromline, timestr,
					   memphystotal, memphysused,
					   memphystotal, memactused,
					   memswaptotal, memswapused,
					   (*memwhy ? memwhy : NULL));
		}
		else {
			/* No row can be computed without these: say which is missing,
			   instead of no memory status at all. The speculative and
			   compressor lines stay optional (vm_stat before OS X 10.9). */
			char memwhy[256];
			static const char *label[] = { "Pages free:", "Pages active:", "Pages inactive:", "Pages wired down:" };
			long value[4];
			int i, named = 0;

			value[0] = pagesfree; value[1] = pagesactive; value[2] = pagesinactive; value[3] = pageswireddown;
			memwhy[0] = '\0';
			if (pgsize <= 0)
				snprintf(memwhy, sizeof(memwhy), "[%s] (vm_stat) has no \"page size of N bytes\" heading", meminfosect);
			for (i = 0; i < 4; i++) {
				size_t n = strlen(memwhy);

				if (value[i] >= 0) continue;
				if (named)
					snprintf(memwhy + n, sizeof(memwhy) - n, ", \"%s\"", label[i]);
				else
					snprintf(memwhy + n, sizeof(memwhy) - n, "%s[%s] (vm_stat) has no readable line \"%s\"",
						 (n ? "; " : ""), meminfosect, label[i]);
				named = 1;
			}
			unix_memory_unreadable(hostname, hinfo, fromline, timestr, memwhy);
		}
	}

	splitmsg_done();
}

