/* SPDX-License-Identifier: GPL-2.0-or-later                                  */
/*
 * tests/rrd/vmstat-by-heading-harness.c
 *
 * Drives the REAL do_vmstat.c the way xymond/do_rrd.c #includes it, with the
 * RRD plumbing stubbed, and prints what would be written to vmstat.rrd: one
 * "dataset=value" per line, for a "data HOST.vmstat" message given on stdin.
 * tests/rrd/vmstat-by-heading.sh feeds it real vmstat output and checks the
 * lines.
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <time.h>

typedef struct strbuffer_t strbuffer_t;	/* misc.h names it; nothing here uses it */
#include "../../lib/misc.h"

char rrdvalues[8192];
static char *names[64];
static int nnames;

enum ostype_t get_ostype(char *osname)
{
	static const struct { const char *n; enum ostype_t o; } t[] = {
		{ "linux", OS_LINUX }, { "freebsd", OS_FREEBSD }, { "netbsd", OS_NETBSD },
		{ "openbsd", OS_OPENBSD }, { "solaris", OS_SOLARIS }, { "aix", OS_AIX }, { NULL, OS_UNKNOWN }
	};
	int i;
	size_t l = strcspn(osname, " \t\r\n");

	for (i = 0; t[i].n; i++) if ((strlen(t[i].n) == l) && (strncmp(osname, t[i].n, l) == 0)) return t[i].o;
	return OS_UNKNOWN;
}
static void setupfn(char *f, char *p) { (void)f; (void)p; }
static int rrddatasets(char *h, char ***n) { (void)h; *n = NULL; return 0; }
static void errprintf(const char *fmt, ...) { (void)fmt; }
static int create_and_update_rrd(char *h, char *t, char *c, char *pp, char *cp[], void *tpl)
{
	(void)h; (void)t; (void)c; (void)pp; (void)tpl;
	for (nnames = 0; cp[nnames] && (nnames < 64); nnames++) {
		/* "DS:name:GAUGE:..." */
		char *s = cp[nnames] + 3;
		names[nnames] = strndup(s, strcspn(s, ":"));
	}

	return 0;
}
#define xfree free

#include "../../xymond/rrd/do_vmstat.c"

int main(void)
{
	static char msg[16384];
	size_t n = fread(msg, 1, sizeof(msg) - 1, stdin);
	char *v, *tok;
	int i = -1;

	msg[n] = '\0';
	if (do_vmstat_rrd("host", "vmstat", "", "", msg, (time_t)1000) != 0) { printf("no update\n"); return 0; }

	/* rrdvalues is "timestamp:v1:v2:...", in the order of names[] */
	v = strdup(rrdvalues);
	for (tok = strtok(v, ":"); tok; tok = strtok(NULL, ":"), i++) {
		if (i >= 0 && i < nnames) printf("%s=%s\n", names[i], tok);
	}
	return 0;
}
