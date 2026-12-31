/* SPDX-License-Identifier: GPL-2.0-or-later                                  */
/*
 * tests/rrd/diskstats-openbsd-harness.c
 *
 * Drives the real do_diskstats.c on an OpenBSD "iostat -D -I" section (the
 * OpenBSD branch of the shared [diskstats] collector), with the RRD plumbing
 * stubbed. The input is real OpenBSD 8.0 output captured in a VM (see the
 * dialect repo samples/diskstats/iostat/openbsd-8.0). OpenBSD reports combined
 * read+write per drive, so this feeds a 2-dataset diskiocomb.<drive>.rrd. Pins:
 *   - the OpenBSD path is chosen (dispatch on the "xfr time" sub-header);
 *   - the columnar block is parsed: names row, then the totals row three fields
 *     per drive (KB, xfr, time);
 *   - ops = xfr and bytes = KB x 1024; cd0/fd0 are dropped.
 *
 * Built under AddressSanitizer/UBSan by the runner.
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <time.h>

char rrdvalues[8192];
static char lastdev[256];
static char wdev[128][256];
static char wval[128][8192];
static int  nw;

static void  setupfn2(char *fmt, char *a, char *b) { (void)fmt; (void)a; snprintf(lastdev, sizeof(lastdev), "%s", b); }
static void *setup_template(char *p[]) { (void)p; return (void *)1; }
static int   create_and_update_rrd(char *h, char *t, char *c, char *pp, char *cp[], void *tpl)
{ (void)h; (void)t; (void)c; (void)pp; (void)cp; (void)tpl;
  if (nw < 128) { snprintf(wdev[nw], sizeof(wdev[0]), "%s", lastdev); snprintf(wval[nw], sizeof(wval[0]), "%s", rrdvalues); nw++; } return 0; }
#define xfree free

#include <stdarg.h>
static void errprintf(const char *fmt, ...) { (void)fmt; } /* do_diskstats.c logs unrecognized devices */
#include "../../xymond/rrd/do_diskstats.c"

static int fails;
static int written(const char *dev) { int i; for (i=0;i<nw;i++) if (!strcmp(wdev[i],dev)) return i; return -1; }
static void dropped(const char *d){ if (written(d)>=0){printf("FAIL: '%s' should be dropped\n",d);fails++;} else printf("ok   dropped %s\n",d);}
static void val(const char *d,const char *want){ int i=written(d);
  if (i<0||strcmp(wval[i],want)){printf("FAIL: %s value '%s', want '%s'\n",d,(i<0?"(none)":wval[i]),want);fails++;}
  else printf("ok   %s = %s\n",d,wval[i]); }

int main(void)
{
	/* real OpenBSD 8.0 `iostat -D -I` (trailing spaces as captured), OS marker */
	char *sample =
		"openbsd\n"
		"               cd0                sd0                fd0 \n"
		"      KB  xfr time       KB  xfr time       KB  xfr time \n"
		"       0    0 0.00  1032466 55423 5.78        0    0 0.00 \n";
	char *buf = strdup(sample);

	do_diskstats_rrd("host", "diskstats", "", "", buf, (time_t)1000);
	free(buf);

	if (nw != 1) { printf("FAIL: expected 1 real drive, got %d\n", nw); fails++; }
	dropped("cd0"); dropped("fd0");

	/* sd0: xfr=55423 -> ops; KB=1032466 -> bytes = 1032466*1024 = 1057245184 */
	val("sd0", "1000:55423:1057245184");

	if (fails) { printf("%d check(s) FAILED\n", fails); return 1; }
	printf("all OpenBSD iostat parse checks ok\n");
	return 0;
}
