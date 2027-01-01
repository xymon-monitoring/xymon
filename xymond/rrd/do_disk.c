/*----------------------------------------------------------------------------*/
/* Xymon RRD handler module.                                                  */
/*                                                                            */
/* Copyright (C) 2004-2011 Henrik Storner <henrik@hswn.dk>                    */
/*                                                                            */
/* This program is released under the GNU General Public License (GPL),       */
/* version 2. See the file "COPYING" for details.                             */
/*                                                                            */
/*----------------------------------------------------------------------------*/

static char disk_rcsid[] = "$Id$";

/*
 * The header df prints when it emits a type column. Detected here rather than
 * from a list of type names - that list was xfs/efs/cxfs, so a Linux "df -PT"
 * reporting ext4 fell through to the plain layout (measured: disk5%.rrd).
 */
static int has_type_column(char *msg)
{
	char *p = msg;

	while (p) {
		if (strncmp(p, "Filesystem", 10) == 0) {
			char *q = p + 10;

			q += strspn(q, " \t");
			if (strncmp(q, "Type", 4) == 0) return 1;
		}
		p = strchr(p, '\n');
		if (p) p++;
	}

	return 0;
}

/*
 * What a Windows disk report has in its first column: a drive letter, bare
 * or with its colon.
 */
static int is_drive_letter(char *s)
{
	if (!isalpha((unsigned char)s[0])) return 0;
	return (s[1] == '\0') || ((s[1] == ':') && (s[2] == '\0'));
}

int do_disk_rrd(char *hostname, char *testname, char *classname, char *pagepaths, char *msg, time_t tstamp)
{
	static char *disk_params[] = { "DS:pct:GAUGE:600:0:100", "DS:used:GAUGE:600:0:U", NULL };
	static void *disk_tpl      = NULL;

	enum { DT_TYPECOL, DT_AS400, DT_NT, DT_UNIX, DT_NETAPP, DT_NETWARE, DT_BBWIN } dsystype;
	char *eoln, *curline;
	static int ptnsetup = 0;
	static pcre2_code *inclpattern = NULL;
	static pcre2_code *exclpattern = NULL;
	pcre2_match_data *ovector;
	pcre2_code *match_re;

	if (strstr(msg, "netapp.pl")) return do_netapp_disk_rrd(hostname, testname, classname, pagepaths, msg, tstamp);
	if (strstr(msg, "dbcheck.pl")) return do_dbcheck_tablespace_rrd(hostname, testname, classname, pagepaths, msg, tstamp);

	if (disk_tpl == NULL) disk_tpl = setup_template(disk_params);

	if (!ptnsetup) {
		char errmsg[120];
		int err;
		PCRE2_SIZE errofs;
		char *ptn;

		ptnsetup = 1;
		ptn = getenv("RRDDISKS");
		if (ptn && strlen(ptn)) {
			inclpattern = pcre2_compile(PCRE2STR(ptn), strlen(ptn), PCRE2_CASELESS, &err, &errofs, NULL);
			if (!inclpattern) {
				pcre2_get_error_message(err, PCRE2BUF(errmsg), sizeof(errmsg));
				errprintf("PCRE compile of RRDDISKS='%s' failed, error %s, offset %zu\n",
						    ptn, errmsg, errofs);
			}
		}
		ptn = getenv("NORRDDISKS");
		if (ptn && strlen(ptn)) {
			exclpattern = pcre2_compile(PCRE2STR(ptn), strlen(ptn), PCRE2_CASELESS, &err, &errofs, NULL);
			if (!exclpattern) {
				pcre2_get_error_message(err, PCRE2BUF(errmsg), sizeof(errmsg));
				errprintf("PCRE compile of NORRDDISKS='%s' failed, error %s, offset %zu\n",
						    ptn, errmsg, errofs);
			}
		}
	}

	/*
	 * DT_TYPECOL: a type column shifts every field one right. Named DT_IRIX
	 * for the df that produced it, but the shape is not IRIX's and the branch
	 * is selected on the message, not the host's OS - removing it with the
	 * platform sent such reports to DT_UNIX, which read the capacity column
	 * as the mount point and stored a pct of 9728 as NaN.
	 */
	if (has_type_column(msg)) dsystype = DT_TYPECOL;
	else if (strstr(msg, "DASD")) dsystype = DT_AS400;
	else if (strstr(msg, "NetWare Volumes")) dsystype = DT_NETWARE;
	else if (strstr(msg, "NetAPP")) dsystype = DT_NETAPP;
	else if (strstr(msg, "Summary")) dsystype = DT_BBWIN; /* BBWin > 0.10 is almost like Windows/NT */
	else if (strstr(msg, "Filesystem")) dsystype = DT_NT;
	else dsystype = DT_UNIX;

	if (dsystype == DT_NT) {
		/*
		 * The MrBig client includes HTML tables with the configured disk thresholds.
		 * We simply cut off that part of the message before doing any trend analysis.
		 */
		char *mrbigstuff = strstr(msg, "<b>Limits:</b>");

		if (mrbigstuff) *mrbigstuff = '\0';
	}

	/*
	 * Francesco Duranti noticed that if we use the "/group" option
	 * when sending the status message, this tricks the parser to 
	 * create an extra filesystem called "/group". So skip the first
	 * line - we never have any disk reports there anyway.
	 */
	curline = strchr(msg, '\n'); if (curline) curline++;
	match_re = (exclpattern ? exclpattern : inclpattern);
	/* ovector sized from match_re but reused for matches against both incl/excl patterns; safe because we only check match/no-match, not substrings */
	ovector = (match_re ? pcre2_match_data_create_from_pattern(match_re, NULL) : NULL);
	if (match_re && !ovector) {
		errprintf("Cannot allocate PCRE match data for disk filtering\n");
		return 0;
	}
	while (curline)  {
		char *fsline, *p;
		char *columns[20];
		int columncount;
		char *diskname = NULL;
		int pused = -1;
		int wanteddisk = 1;
		long long aused = 0;

		eoln = strchr(curline, '\n'); if (eoln) *eoln = '\0';

		/* AS/400 reports must contain the word DASD */
		if ((dsystype == DT_AS400) && (strstr(curline, "DASD") == NULL)) goto nextline;

		/* All clients except AS/400 report the mount-point with slashes - ALSO Win32 clients. */
		if ((dsystype != DT_AS400) && (strchr(curline, '/') == NULL)) goto nextline;

		/* red/yellow filesystems show up twice */
		if ((dsystype != DT_NETAPP) && (dsystype != DT_NETWARE) && (dsystype != DT_AS400)) {
			if (*curline == '&') goto nextline; 
			if ((strstr(curline, " red ") || strstr(curline, " yellow "))) goto nextline;
		}

		for (columncount=0; (columncount<20); columncount++) columns[columncount] = "";
		fsline = xstrdup(curline); columncount = 0; p = strtok(fsline, " ");
		while (p && (columncount < 20)) { columns[columncount++] = p; p = strtok(NULL, " "); }

		/*
		 * A row without a reading: an unreachable mount is reported with "-"
		 * sizes (nothing measured them) and 100% so the column goes red.
		 * Trending it would write a full filesystem over the pre-outage
		 * readings, so it is skipped. The test is on the values, not the
		 * device name; the one df writing this shape itself, AIX "df -Ik" on
		 * /proc, carried no reading either and trended as zeros.
		 */
		if ((strcmp(columns[1], "-") == 0) && (strcmp(columns[2], "-") == 0)) {
			xfree(fsline);
			goto nextline;
		}

		/*
		 * Some Unix filesystem reports contain the word "Filesystem", so a
		 * report that started as DT_NT becomes DT_UNIX at the first row that
		 * is not a Windows one. A slash in the first column proves it, but its
		 * absence does not disprove it: df names plenty of devices without
		 * one ("none", "tmpfs", "rootfs", a ZFS pool), and such a row ahead of
		 * every /dev/... row was trended under its device name -- /mnt/wsl as
		 * "disk,none.rrd". So a row is Windows only when its first column is
		 * a drive letter, which is all a Windows report puts there.
		 */
		if ( (dsystype == DT_NT) && (*(columns[5])) &&
		     (strchr(columns[0], '/') || ((*(columns[5]) == '/') && !is_drive_letter(columns[0]))) )
			dsystype = DT_UNIX;

		switch (dsystype) {
		  case DT_TYPECOL:
			diskname = xstrdup(columns[6]);
			p = strchr(columns[5], '%'); if (p) *p = ' ';
			pused = atoi(columns[5]);
			aused = str2ll(columns[3], NULL);
			break;

		  case DT_AS400:
			diskname = xstrdup("/DASD");
			p = strchr(columns[columncount-1], '%'); if (p) *p = ' ';
			/* 
			 * Yikes ... the format of this line varies depending on the color.
			 * Red:
			 *    March 23, 2005 12:32:54 PM EST DASD on deltacdc at panic level at 90.4967% 
			 * Yellow: 
			 *    April 4, 2005 9:20:26 AM EST DASD on deltacdc at warning level at 81.8919%
			 * Green:
			 *    April 3, 2005 7:53:53 PM EST DASD on deltacdc OK at 79.6986%
			 *
			 * So we'll just pick out the number from the last column.
			 */
			pused = atoi(columns[columncount-1]);
			aused = 0; /* Not available */
			break;
		  case DT_NT:
		  case DT_BBWIN:
			diskname = xmalloc(strlen(columns[0])+2);
			sprintf(diskname, "/%s", columns[0]);
			p = strchr(columns[4], '%'); if (p) *p = ' ';
			pused = atoi(columns[4]);
			aused = str2ll(columns[2], NULL);
			break;
		  case DT_UNIX:
			diskname = xstrdup(columns[5]);
			p = strchr(columns[4], '%'); if (p) *p = ' ';
			pused = atoi(columns[4]);
			aused = str2ll(columns[2], NULL);
			break;
		  case DT_NETAPP:
			diskname = xstrdup(columns[1]);
			pused = atoi(columns[5]);
			p = columns[3] + strspn(columns[3], "0123456789");
			aused = str2ll(columns[3], NULL);
			/* Convert to KB if there's a modifier after the numbers */
			if (*p == 'M') aused *= 1024;
			else if (*p == 'G') aused *= (1024*1024);
			else if (*p == 'T') aused *= (1024*1024*1024);
			break;
		  case DT_NETWARE:
			diskname = xstrdup(columns[1]);
			aused = str2ll(columns[3], NULL);
			pused = atoi(columns[7]);
			break;
		}

		/* Check include/exclude patterns */
		wanteddisk = 1;
		if (exclpattern) {
			int result;

			result = pcre2_match(exclpattern, PCRE2STR(diskname), strlen(diskname),
					     0, 0, ovector, NULL);

			wanteddisk = (result < 0);
		}
		if (wanteddisk && inclpattern) {
			int result;

			result = pcre2_match(inclpattern, PCRE2STR(diskname), strlen(diskname),
					     0, 0, ovector, NULL);

			wanteddisk = (result >= 0);
		}

		if (wanteddisk && diskname && (pused != -1)) {
			p = diskname; while ((p = strchr(p, '/')) != NULL) { *p = ','; }
			if (strcmp(diskname, ",") == 0) {
				diskname = xrealloc(diskname, 6);
				strcpy(diskname, ",root");
			}

			/* 
			 * Use testname here. 
			 * The disk-handler also gets data from NetAPP inode- and qtree-messages,
			 * that are virtually identical to the disk-messages. So lets just handle
			 * all of it by using the testname as part of the filename.
			 */
			setupfn2("%s%s.rrd", testname, diskname);
			snprintf(rrdvalues, sizeof(rrdvalues), "%d:%d:%lld", (int)tstamp, pused, aused);
			create_and_update_rrd(hostname, testname, classname, pagepaths, disk_params, disk_tpl);
		}
		if (diskname) { xfree(diskname); diskname = NULL; }

		if (eoln) *eoln = '\n';
		xfree(fsline);

nextline:
		curline = (eoln ? (eoln+1) : NULL);
	}
	if (ovector) pcre2_match_data_free(ovector);

	return 0;
}
