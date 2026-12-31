/* SPDX-License-Identifier: GPL-2.0-or-later                                  */
/*
 * tests/rrd/diskstats-freebsd-harness.c
 *
 * Drives the real do_diskstats.c on a FreeBSD "iostat -x -I" section (the
 * FreeBSD branch of the shared [diskstats] collector), with the RRD plumbing
 * stubbed. The input is real FreeBSD 15.2 output captured in a VM (see the
 * dialect repo samples/diskstats/iostat/freebsd-15.2-RELEASE). Pins:
 *   - the FreeBSD path is chosen (dispatch on the "kr/i" header);
 *   - one diskio RRD per drive (vtbd0 here);
 *   - cd0 (optical) and pass0 (CAM passthrough) are dropped;
 *   - rops/wops come from r/i and w/i, rbytes/wbytes from kr/i and kw/i (x1024).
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
static int  ncreate;		/* every RRD create, uncapped by the 128-slot store above */

static void  setupfn2(char *fmt, char *a, char *b) { (void)fmt; (void)a; snprintf(lastdev, sizeof(lastdev), "%s", b); }
static void *setup_template(char *p[]) { (void)p; return (void *)1; }
static int   create_and_update_rrd(char *h, char *t, char *c, char *pp, char *cp[], void *tpl)
{ (void)h; (void)t; (void)c; (void)pp; (void)cp; (void)tpl; ncreate++;
  if (nw < 128) { snprintf(wdev[nw], sizeof(wdev[0]), "%s", lastdev); snprintf(wval[nw], sizeof(wval[0]), "%s", rrdvalues); nw++; } return 0; }
#define xfree free

#include <stdarg.h>
static void errprintf(const char *fmt, ...) { (void)fmt; } /* do_diskstats.c logs unrecognized devices */
#include "../../xymond/rrd/do_diskstats.c"

static int fails;
static int written(const char *dev) { int i; for (i=0;i<nw;i++) if (!strcmp(wdev[i],dev)) return i; return -1; }
static void kept(const char *d){ if (written(d)<0){printf("FAIL: drive '%s' not recorded\n",d);fails++;} else printf("ok   kept %s\n",d);}
static void dropped(const char *d){ if (written(d)>=0){printf("FAIL: '%s' should be dropped\n",d);fails++;} else printf("ok   dropped %s\n",d);}

int main(void)
{
	/* real FreeBSD 15.2 `iostat -x -I`, with the client's OS-name marker first */
	char *sample =
		"freebsd\n"
		"                        extended device statistics  \n"
		"device           r/i         w/i         kr/i         kw/i qlen   tsvc_t/i      sb/i  \n"
		"vtbd0         1409.0        26.0      30928.0        944.0    0        0.2       0.2 \n"
		"cd0              0.0         0.0          0.0          0.0    0        0.0       0.0 \n"
		"pass0            0.0         0.0          0.0          0.0    0        0.0       0.0 \n";
	char *buf = strdup(sample);

	do_diskstats_rrd("host", "diskstats", "", "", buf, (time_t)1000);
	free(buf);

	kept("vtbd0");
	dropped("cd0"); dropped("pass0"); dropped("device");

	/* vtbd0: r/i=1409 w/i=26; kr/i=30928 KB kw/i=944 KB
	 * -> 1000:rops:wops:rbytes:wbytes, bytes = KB * 1024 */
	{
		int i = written("vtbd0");
		char want[128];
		snprintf(want, sizeof(want), "1000:1409:26:%llu:%llu",
			 (unsigned long long)(30928.0*1024.0+0.5), (unsigned long long)(944.0*1024.0+0.5));
		if (i < 0 || strcmp(wval[i], want) != 0)
			{ printf("FAIL: vtbd0 value '%s', want '%s'\n", (i<0?"(none)":wval[i]), want); fails++; }
		else printf("ok   vtbd0 value %s\n", wval[i]);
	}

	/* Per-host device cap (juvuori, #1114): more than DISKSTATS_MAXDEV drives
	 * must yield at most that many RRDs, like the Linux path. Without the cap,
	 * do_diskstats_freebsd() wrote one RRD per line. */
	{
		static char big[32768];
		size_t off;
		int k;
		char *cb;

		off = (size_t)snprintf(big, sizeof(big),
			"freebsd\ndevice     r/i     w/i    kr/i    kw/i  ms/r  ms/w\n");
		for (k = 0; k < DISKSTATS_MAXDEV + 44; k++)	/* 300 well-formed drives */
			off += (size_t)snprintf(big + off, sizeof(big) - off,
				"ada%d 1.0 1.0 1.0 1.0\n", k);
		cb = strdup(big);
		nw = 0; ncreate = 0;
		do_diskstats_rrd("host", "diskstats", "", "", cb, (time_t)3000);
		free(cb);
		if (ncreate != DISKSTATS_MAXDEV) {
			printf("FAIL: device cap: %d RRDs created from 300 drives, want %d\n", ncreate, DISKSTATS_MAXDEV);
			fails++;
		} else printf("ok   device cap %d\n", ncreate);
	}

	if (fails) { printf("%d check(s) FAILED\n", fails); return 1; }
	printf("all FreeBSD iostat parse checks ok\n");
	return 0;
}
