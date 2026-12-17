/*----------------------------------------------------------------------------*/
/* Xymon RRD handler module.                                                  */
/*                                                                            */
/* Copyright (C) 2004-2011 Henrik Storner <henrik@hswn.dk>                    */
/*                                                                            */
/* This program is released under the GNU General Public License (GPL),       */
/* version 2. See the file "COPYING" for details.                             */
/*                                                                            */
/*----------------------------------------------------------------------------*/

static char vmstat_rcsid[] = "$Id$";

typedef struct vmstat_layout_t {
	int index;
	char *name;
} vmstat_layout_t;

/* This one matches the vmstat output from Solaris 8, possibly earlier ones as well */
/* LARRD 0.43c compatible. */
static vmstat_layout_t vmstat_solaris_layout[] = {
	{ 0, "cpu_r" },
	{ 1, "cpu_b" },
	{ 2, "cpu_w" },
	{ 3, "mem_swap" },
	{ 4, "mem_free" },
	{ 5, "mem_re" },
	{ 6, "mem_mf" },
	{ 7, "mem_pi" },
	{ 8, "mem_po" },
	{ 11, "sr" },
	{ 16, "cpu_int" },
	{ 17, "cpu_syc" },
	{ 18, "cpu_csw" },
	{ 19, "cpu_usr" },
	{ 20, "cpu_sys" },
	{ 21, "cpu_idl" },
	{ -1, NULL }
};

/* This one for AIX */
/* LARRD 0.43c compatible */
static vmstat_layout_t vmstat_aix_layout[] = {
	{ 0, "cpu_r" },
	{ 1, "cpu_b" },
	{ 2, "mem_avm" },
	{ 3, "mem_free" },
	{ 4, "mem_re" },
	{ 5, "mem_pi" },
	{ 6, "mem_po" },
	{ 7, "mem_fr" },
	{ 8, "sr" },
	{ 9, "mem_cy" },
	{ 10, "cpu_int" },
	{ 11, "cpu_syc" },
	{ 12, "cpu_csw" },
	{ 13, "cpu_usr" },
	{ 14, "cpu_sys" },
	{ 15, "cpu_idl" },
	{ 16, "cpu_wait" },
        { 17, "cpu_pc" },
        { 18, "cpu_ec" },
	{ -1, NULL }
};

/* This is for AIX running on Power5 cpu's. */
static vmstat_layout_t vmstat_aix_power5_layout[] = {
	{ 0, "cpu_r" },
	{ 1, "cpu_b" },
	{ 2, "mem_avm" },
	{ 3, "mem_free" },
	{ 4, "mem_re" },
	{ 5, "mem_pi" },
	{ 6, "mem_po" },
	{ 7, "mem_fr" },
	{ 8, "sr" },
	{ 9, "mem_cy" },
	{ 10, "cpu_int" },
	{ 11, "cpu_syc" },
	{ 12, "cpu_csw" },
	{ 13, "cpu_usr" },
	{ 14, "cpu_sys" },
	{ 15, "cpu_idl" },
	{ 16, "cpu_wait" },
	{ 17, "cpu_pc" },
	{ 18, "cpu_ec" },
	{ -1, NULL }
};

static vmstat_layout_t vmstat_freebsd_layout[] = {
	{ 0, "cpu_r" },
	{ 1, "cpu_b" },
	{ 2, "cpu_w" },
	{ 3, "mem_avm" },
	{ 4, "mem_free" },
	{ 5, "mem_flt" },
	{ 6, "mem_re" },
	{ 7, "mem_pi" },
	{ 8, "mem_po" },
	{ 9, "mem_fr" },
	{ 10, "sr" },
	{ 11, "dsk_da0" },
	{ 12, "dsk_pa0" },
	{ 13, "cpu_int" },
	{ 14, "cpu_syc" },
	{ 15, "cpu_csw" },
	{ 16, "cpu_usr" },
	{ 17, "cpu_sys" },
	{ 18, "cpu_idl" },
	{ -1, NULL }
};

/* This one matches NetBSD 2.0 */
/* LARRD 0.43c does not support NetBSD */
static vmstat_layout_t vmstat_netbsd_layout[] = {
	{ 0, "cpu_r" },
	{ 1, "cpu_b" },
	{ 2, "cpu_w" },
	{ 3, "mem_avm" },
	{ 4, "mem_free" },
	{ 5, "mem_flt" },
	{ 6, "mem_re" },
	{ 7, "mem_pi" },
	{ 8, "mem_po" },
	{ 9, "mem_fr" },
	{ 10, "sr" },
	{ 11, "dsk_f0" },
	{ 12, "dsk_m0" },
	{ 13, "dsk_w0" },
	{ 14, "cpu_int" },
	{ 15, "cpu_syc" },
	{ 16, "cpu_csw" },
	{ 17, "cpu_usr" },
	{ 18, "cpu_sys" },
	{ 19, "cpu_idl" },
	{ -1, NULL }
};

static vmstat_layout_t vmstat_openbsd_layout[] = {
	{ 0, "cpu_r" },
	{ 1, "cpu_b" },
	{ 2, "cpu_w" },
	{ 3, "mem_avm" },
	{ 4, "mem_free" },
	{ 5, "mem_flt" },
	{ 6, "mem_re" },
	{ 7, "mem_pi" },
	{ 8, "mem_po" },
	{ 9, "mem_fr" },
	{ 10, "sr" },
	{ 11, "dsk_wd0" },
	{ 12, "dsk_cd0" },
	{ 13, "cpu_int" },
	{ 14, "cpu_syc" },
	{ 15, "cpu_csw" },
	{ 16, "cpu_usr" },
	{ 17, "cpu_sys" },
	{ 18, "cpu_idl" },
	{ -1, NULL }
};

/* This one for HP/UX */
/* LARRD 0.43c does not support HP-UX */
static vmstat_layout_t vmstat_hpux_layout[] = {
	{ 0, "cpu_r" },
	{ 1, "cpu_b" },
	{ 2, "cpu_w" },
	{ 3, "mem_avm" },
	{ 4, "mem_free" },
	{ 5, "mem_re" },
	{ 6, "mem_flt" },
	{ 7, "mem_pi" },
	{ 8, "mem_po" },
	{ 9, "mem_fr" },
	{ 11, "sr" },
	{ 12, "cpu_int" },
	{ 14, "cpu_csw" },
	{ 15, "cpu_usr" },
	{ 16, "cpu_sys" },
	{ 17, "cpu_idl" },
	{ -1, NULL }
};

/* This one is all newer Linux procps versions, with kernel 2.4+ */
/* NOT compatible with LARRD 0.43c */
static vmstat_layout_t vmstat_linux_layout[] = {
	{ 0, "cpu_r" },
	{ 1, "cpu_b" },
	{ -1, "cpu_w" },	/* Not present for 2.4+ kernels, so log as "Undefined" */
	{ 2, "mem_swpd" },
	{ 3, "mem_free" },
	{ 4, "mem_buff" },
	{ 5, "mem_cach" },
	{ 6, "mem_si" },
	{ 7, "mem_so" },
	{ 8, "dsk_bi" },
	{ 9, "dsk_bo" },
	{ 10, "cpu_int" },
	{ 11, "cpu_csw" },
	{ 12, "cpu_usr" },
	{ 13, "cpu_sys" },
	{ 14, "cpu_idl" },
	{ 15, "cpu_wait"  },	/* Requires kernel 2.6, but may not be present */
	{ -1, NULL }
};

/*
 * This one is for Red Hat Enterprise Linux 3. Identical to the "linux" layout,
 * except Red Hat for some reason decided to swap the cpu_wait and cpu_idle columns.
 */
/* NOT compatible with LARRD 0.43c */
static vmstat_layout_t vmstat_rhel3_layout[] = {
	{ 0, "cpu_r" },
	{ 1, "cpu_b" },
	{ -1, "cpu_w" },
	{ 2, "mem_swpd" },
	{ 3, "mem_free" },
	{ 4, "mem_buff" },
	{ 5, "mem_cach" },
	{ 6, "mem_si" },
	{ 7, "mem_so" },
	{ 8, "dsk_bi" },
	{ 9, "dsk_bo" },
	{ 10, "cpu_int" },
	{ 11, "cpu_csw" },
	{ 12, "cpu_usr" },
	{ 13, "cpu_sys" },
	{ 14, "cpu_wait" },
	{ 15, "cpu_idl"  },
	{ -1, NULL }
};

/* This one is for Debian 3.0 (Woody), and possibly others with a Linux 2.2 kernel */
/* NOT compatible with LARRD 0.43c */
static vmstat_layout_t vmstat_linux22_layout[] = {
	{ 0, "cpu_r" },
	{ 1, "cpu_b" },
	{ 2, "cpu_w" },
	{ 3, "mem_swpd" },
	{ 4, "mem_free" },
	{ 5, "mem_buff" },
	{ 6, "mem_cach" },
	{ 7, "mem_si" },
	{ 8, "mem_so" },
	{ 9, "dsk_bi" },
	{ 10, "dsk_bo" },
	{ 11, "cpu_int" },
	{ 12, "cpu_csw" },
	{ 13, "cpu_usr" },
	{ 14, "cpu_sys" },
	{ 15, "cpu_idl" },
	{ -1, "cpu_wait" },
	{ -1, NULL }
};

#define MAX_VMSTAT_VALUES 30

/*
 * Reading the columns by their heading (#546). xymond_client sends vmstat's
 * heading line after the data line; where it is there, and on the platforms
 * whose vmstat output this was checked against, each dataset is taken from
 * the column of its name instead of from a fixed position, so a column the
 * layout above does not expect (NetBSD and OpenBSD print no "w"; the number
 * of disk columns follows the host's disks) no longer shifts the ones after it.
 * The dataset names, and so the RRD files and graphs, stay as they are.
 */
static struct { char *ds; char *heading; } vmstat_headings[] = {
	{ "cpu_r", "r" }, { "cpu_b", "b" }, { "cpu_w", "w" },
	{ "mem_avm", "avm" }, { "mem_free", "free" }, { "mem_free", "fre" },
	{ "mem_swap", "swap" }, { "mem_swpd", "swpd" }, { "mem_buff", "buff" }, { "mem_cach", "cache" },
	{ "mem_si", "si" }, { "mem_so", "so" }, { "dsk_bi", "bi" }, { "dsk_bo", "bo" },
	{ "mem_flt", "flt" }, { "mem_re", "re" }, { "mem_mf", "mf" }, { "mem_pi", "pi" },
	{ "mem_po", "po" }, { "mem_fr", "fr" }, { "mem_de", "de" }, { "sr", "sr" },
	{ "cpu_int", "in" }, { "cpu_int", "int" }, { "cpu_syc", "sys" }, { "cpu_csw", "cs" },
	{ "cpu_usr", "us" }, { "cpu_idl", "id" }, { "cpu_wait", "wa" },
	/* "sy" is both system calls and system CPU on the BSDs and Solaris, in that
	   order; Linux prints only the second. cpu_syc and cpu_sys are below. */
	{ NULL, NULL }
};

/* A memory column in KB: OpenBSD prints "4860M", FreeBSD the bytes. */
static long long vmstat_kb(const char *w, enum ostype_t ostype)
{
	char *end;
	double v = strtod(w, &end);

	switch (*end) {
	  case 'K': return (long long)v;
	  case 'M': return (long long)(v * 1024);
	  case 'G': return (long long)(v * 1024 * 1024);
	  case 'T': return (long long)(v * 1024 * 1024 * 1024);
	}
	return ((ostype == OS_FREEBSD) ? (long long)(v / 1024) : (long long)v);
}

/* Words of a line, at most max; returns how many. */
static int vmstat_words(char *line, char **words, int max)
{
	int n = 0;
	char *p = strtok(line, " \t\r");

	while (p && (n < max)) { words[n++] = p; p = strtok(NULL, " \t\r"); }
	return n;
}

/*
 * Fill "value" with the dataset "ds" taken by its heading; 0 if the heading
 * has no such column, and the dataset is unknown.
 */
static int vmstat_by_heading(char *ds, char **head, char **data, int n, int diskidx, enum ostype_t ostype, long long *value)
{
	int i, col = -1, sy1 = -1, sy2 = -1, sr = -1, faults = -1;

	for (i = 0; (i < n); i++) {
		if (strcmp(head[i], "sy") == 0) { if (sy1 < 0) sy1 = i; else sy2 = i; }
		if ((strcmp(head[i], "sr") == 0) && (sr < 0)) sr = i;
		if (((strcmp(head[i], "in") == 0) || (strcmp(head[i], "int") == 0)) && (faults < 0)) faults = i;
	}

	if (strcmp(ds, "cpu_sys") == 0) col = ((sy2 >= 0) ? sy2 : sy1);
	else if ((strcmp(ds, "cpu_syc") == 0) && (sy2 >= 0)) col = sy1;
	else if ((strncmp(ds, "dsk_", 4) == 0) && strcmp(ds, "dsk_bi") && strcmp(ds, "dsk_bo")) {
		/* A BSD disk column: the diskidx-th between "sr" and the faults */
		if ((sr >= 0) && (faults > sr + 1 + diskidx)) col = sr + 1 + diskidx;
	}
	if (col < 0) {
		int h;

		for (h = 0; (col < 0) && vmstat_headings[h].ds; h++) {
			if (strcmp(vmstat_headings[h].ds, ds) != 0) continue;
			for (i = 0; (i < n); i++) if (strcmp(head[i], vmstat_headings[h].heading) == 0) { col = i; break; }
		}
	}
	if (col < 0) return 0;

	if ((strcmp(ds, "mem_avm") == 0) || (strcmp(ds, "mem_free") == 0)) *value = vmstat_kb(data[col], ostype);
	else *value = strtoll(data[col], NULL, 10);
	return 1;
}

int do_vmstat_rrd(char *hostname, char *testname, char *classname, char *pagepaths, char *msg, time_t tstamp)
{
	enum ostype_t ostype;
	vmstat_layout_t *layout = NULL;
	char *datapart = msg;
	int values[MAX_VMSTAT_VALUES];
	char *headline = NULL, *dataline = NULL;
	int defcount, defidx, datacount, result;
	char *p;
	char **creparams;

	if ((strncmp(msg, "status", 6) == 0) || (strncmp(msg, "data", 4) == 0)) {
		/* Full message, including "status" or "data" line - so skip the first line. */
		datapart = strchr(msg, '\n');
		if (datapart) {
			datapart++; 
		}
		else {
			errprintf("Too few lines (only 1) in vmstat report from %s\n", hostname);
			return -1;
		}
	}

	ostype = get_ostype(datapart);
	datapart = strchr(datapart, '\n');
	if (datapart) {
		datapart++; 
	}
	else {
		errprintf("Too few lines (only 1 or 2) in vmstat report from %s\n", hostname);
		return -1;
	}

	/* Pick up the values in the datapart line. Stop at newline. */
	p = strchr(datapart, '\n'); if (p) *p = '\0';
	/* The heading line after it, if xymond_client sent one (#546) */
	if (p && *(p+1) && !isdigit((unsigned char)*(p+1 + strspn(p+1, " \t")))) {
		char *e;

		headline = strdup(p+1);
		e = strchr(headline, '\n'); if (e) *e = '\0';
	}
	dataline = strdup(datapart);
	p = strtok(datapart, " "); datacount = 0;
	while (p && (datacount < MAX_VMSTAT_VALUES)) {
 
         /* Removing . and , from the numbers */
         char *p1, *p2;
         while ( (p1 = strchr(p,'.')) != NULL ) {
            memmove(p1, p1+1, strlen(p1+1)+1);	/* overlapping: not strcpy */
         }
         while ( (p2 = strchr(p,',')) != NULL ) {
            memmove(p2, p2+1, strlen(p2+1)+1);
         }
 
		values[datacount++] = atoi(p);
		p = strtok(NULL, " ");
	}

	/* Must do this now, to check on the layout of any existing file */
	setupfn("%s.rrd", "vmstat");

	switch (ostype) {
	  case OS_SOLARIS: 
		layout = vmstat_solaris_layout; break;

	  case OS_AIX: 
		/* Special, because there are two layouts for AIX */
		{
			char **dsnames = NULL;
			int dscount, i;

			dscount = rrddatasets(hostname, &dsnames);
			layout = ((dscount == 17) ? vmstat_aix_layout : vmstat_aix_power5_layout);

			if ((dscount > 0) && dsnames) {
				/* Free the dsnames list */
				for (i=0; (i<dscount); i++) xfree(dsnames[i]);
				xfree(dsnames);
			}
		}
		break;

	  case OS_HPUX: 
		layout = vmstat_hpux_layout; break;
	  case OS_FREEBSD:
		layout = vmstat_freebsd_layout; break;
	  case OS_NETBSD:
		layout = vmstat_netbsd_layout; break;
	  case OS_OPENBSD:
		layout = vmstat_openbsd_layout; break;
	  case OS_LINUX22:
		layout = vmstat_linux22_layout; break;
	  case OS_LINUX:
	  case OS_ZVM:
	  case OS_ZVSE:
	  case OS_ZOS:
		layout = vmstat_linux_layout; break;
	  case OS_RHEL3:
		layout = vmstat_rhel3_layout; break;
	  case OS_UNKNOWN:
		errprintf("Host '%s' reports vmstat for an unknown OS\n", hostname);
		break;
	  default:
		errprintf("Cannot handle vmstat from host '%s' \n", hostname);
		break;
	}

	if (layout == NULL) {
		if (headline) xfree(headline);
		if (dataline) xfree(dataline);
		return -1;
	}

	/* How many values are defined in the dataset ? */
	for (defcount = 0; (layout[defcount].name); defcount++) ;

	/* Setup the create-parameters */
	creparams = (char **)malloc((defcount+1)*sizeof(char *));
	for (defidx=0; (defidx < defcount); defidx++) {
		creparams[defidx] = (char *)malloc(strlen(layout[defidx].name) + strlen("DS::GAUGE:600:0:U") + 1);
		sprintf(creparams[defidx], "DS:%s:GAUGE:600:0:U", layout[defidx].name);
	}
	creparams[defcount] = NULL;

	/* Setup the update string, picking out values according to the layout */
	p = rrdvalues + snprintf(rrdvalues, sizeof(rrdvalues), "%d", (int)tstamp);
	{
		char *head[MAX_VMSTAT_VALUES], *data[MAX_VMSTAT_VALUES];
		int nhead = 0, ndata = 0, byheading = 0, diskidx = 0;

		/* By heading only where the output was checked; the others keep
		   their layout, and so does a heading that does not match the row. */
		switch (ostype) {
		  case OS_LINUX: case OS_FREEBSD: case OS_NETBSD: case OS_OPENBSD: case OS_SOLARIS:
			if (headline && dataline) {
				nhead = vmstat_words(headline, head, MAX_VMSTAT_VALUES);
				ndata = vmstat_words(dataline, data, MAX_VMSTAT_VALUES);
				byheading = ((nhead > 0) && (nhead == ndata));
			}
			break;
		  default: break;
		}

		for (defidx=0; (defidx < defcount); defidx++) {
			int dataidx = layout[defidx].index;

			if (byheading) {
				long long v;
				int isdisk = ((strncmp(layout[defidx].name, "dsk_", 4) == 0) &&
					      strcmp(layout[defidx].name, "dsk_bi") && strcmp(layout[defidx].name, "dsk_bo"));

				if (vmstat_by_heading(layout[defidx].name, head, data, nhead, diskidx, ostype, &v))
					p += snprintf(p, sizeof(rrdvalues)-(p-rrdvalues), ":%lld", v);
				else
					p += snprintf(p, sizeof(rrdvalues)-(p-rrdvalues), ":U");
				if (isdisk) diskidx++;
			}
			else if ((dataidx >= datacount) || (dataidx == -1)) {
				p += snprintf(p, sizeof(rrdvalues)-(p-rrdvalues), ":U");
			}
			else {
				p += snprintf(p, sizeof(rrdvalues)-(p-rrdvalues), ":%d", values[layout[defidx].index]);
			}
		}
	}
	if (headline) xfree(headline);
	if (dataline) xfree(dataline);

	result = create_and_update_rrd(hostname, testname, classname, pagepaths, creparams, NULL);

	for (defidx=0; (defidx < defcount); defidx++) xfree(creparams[defidx]);
	xfree(creparams);

	return result;
}

