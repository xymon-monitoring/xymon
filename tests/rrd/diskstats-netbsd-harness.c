/* SPDX-License-Identifier: GPL-2.0-or-later                                  */
/*
 * tests/rrd/diskstats-netbsd-harness.c
 *
 * Drives the real do_diskstats.c on a NetBSD "iostat -x -I" section (the BSD
 * branch of the same [diskstats] collector), with the RRD plumbing stubbed.
 * The input is real NetBSD 11.1 output captured in a VM (see the dialect repo
 * samples/iostat/iostat/netbsd-11.1). Pins:
 *   - the iostat path is chosen (dispatch on the "read KB/t" header);
 *   - one diskio RRD per drive: ld0 (virtio), wd0/wd1 (ide), sd0 (scsi);
 *   - cd0 (optical) and fd0 (floppy) are dropped;
 *   - rops/wops come from the cumulative "xfr" columns and rbytes/wbytes from
 *     the cumulative "MB" columns (x 1048576);
 *   - GPT wedges (dk0, dk1) are kept but stored in the diskiopart namespace,
 *     not diskio, so a whole disk and its wedges are never summed together.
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
static char lastns[256];
static char lastdev[256];
static char wns[128][256];
static char wdev[128][256];
static char wval[128][8192];
static int  nw;
static int  ncreate;		/* every RRD create, uncapped by the 128-slot store above */

static void  setupfn2(char *fmt, char *a, char *b) { (void)fmt; snprintf(lastns, sizeof(lastns), "%s", a); snprintf(lastdev, sizeof(lastdev), "%s", b); }
static void *setup_template(char *p[]) { (void)p; return (void *)1; }
static int   create_and_update_rrd(char *h, char *t, char *c, char *pp, char *cp[], void *tpl)
{ (void)h; (void)t; (void)c; (void)pp; (void)cp; (void)tpl; ncreate++;
  if (nw < 128) { snprintf(wns[nw], sizeof(wns[0]), "%s", lastns); snprintf(wdev[nw], sizeof(wdev[0]), "%s", lastdev); snprintf(wval[nw], sizeof(wval[0]), "%s", rrdvalues); nw++; } return 0; }
#define xfree free

#include <stdarg.h>
static void errprintf(const char *fmt, ...) { (void)fmt; } /* do_diskstats.c logs unrecognized devices */
#include "../../xymond/rrd/do_diskstats.c"

static int fails;
static int written(const char *dev) { int i; for (i=0;i<nw;i++) if (!strcmp(wdev[i],dev)) return i; return -1; }
static void kept(const char *d){ if (written(d)<0){printf("FAIL: drive '%s' not recorded\n",d);fails++;} else printf("ok   kept %s\n",d);}
static void dropped(const char *d){ if (written(d)>=0){printf("FAIL: '%s' should be dropped\n",d);fails++;} else printf("ok   dropped %s\n",d);}
static void in_ns(const char *d,const char *want){ int i=written(d); const char *g=(i<0?"(none)":wns[i]); if(strcmp(g,want)){printf("FAIL: '%s' in namespace '%s', want '%s'\n",d,g,want);fails++;} else printf("ok   %s -> %s\n",d,want);}

int main(void)
{
	/* real NetBSD 11.1 `iostat -x -I`, with the client's OS-name marker line first */
	char *sample =
		"netbsd\n"
		"device  read KB/t    xfr   time     MB   write KB/t    xfr   time     MB\n"
		"ld0         60.29    319   0.01    18.78       0.00      0   0.01     0.00\n"
		"fd0          0.00      0   0.00     0.00       0.00      0   0.00     0.00\n"
		"wd0         60.29    319   0.07    18.78       0.00      0   0.07     0.00\n"
		"wd1         60.29    319   0.04    18.78       0.00      0   0.04     0.00\n"
		"sd0         60.29    319   0.08    18.78       0.00      0   0.08     0.00\n"
		"cd0          4.66    698   0.18     3.18       0.00      0   0.18     0.00\n";
	char *buf = strdup(sample);

	do_diskstats_rrd("host", "diskstats", "", "", buf, (time_t)1000);
	free(buf);

	kept("ld0"); kept("wd0"); kept("wd1"); kept("sd0");
	dropped("fd0"); dropped("cd0"); dropped("device");

	/* ld0: xfr read=319 write=0; MB read=18.78 write=0.00
	 * -> 1000:rops:wops:rbytes:wbytes, bytes = round(MB * 1048576) */
	{
		int i = written("ld0");
		char want[128];
		unsigned long long rb = (unsigned long long)(18.78 * 1048576.0 + 0.5);
		snprintf(want, sizeof(want), "1000:319:0:%llu:0", rb);
		if (i < 0 || strcmp(wval[i], want) != 0) {
			printf("FAIL: ld0 value '%s', want '%s'\n", (i<0?"(none)":wval[i]), want); fails++;
		} else printf("ok   ld0 value %s\n", wval[i]);
	}

	/* Real NetBSD 10.2 `iostat -x -I` on a GPT disk with wedges (issue #546):
	 * ld0 is the whole GPT disk, dk0/dk1 are its wedges -- dk1's counters track
	 * ld0 almost exactly, so counting a disk and its wedges on one graph would
	 * double it. sd0 is a separate disklabeled disk. Whole disks must land in
	 * the diskio namespace and wedges in diskiopart, so neither graph sums
	 * overlapping layers. */
	nw = 0;
	{
		char *wsample =
			"netbsd\n"
			"device  read KB/t    xfr   time     MB   write KB/t    xfr   time     MB\n"
			"ld0         16.53 2321377 10620.71 37475.65      39.72 2322561 10620.71 90098.90\n"
			"dk0         11.61    768   0.56     8.71       0.00      0   0.56     0.00\n"
			"dk1         16.53 2320529 10639.44 37466.89      39.72 2322561 10639.44 90098.90\n"
			"sd0         56.31 1414323 5190.24 77778.60      51.70 576450 5190.24 29102.69\n";
		char *wbuf = strdup(wsample);

		do_diskstats_rrd("host", "diskstats", "", "", wbuf, (time_t)2000);
		free(wbuf);

		kept("ld0"); kept("dk0"); kept("dk1"); kept("sd0");
		in_ns("ld0", "diskio");       in_ns("sd0", "diskio");
		in_ns("dk0", "diskiopart");  in_ns("dk1", "diskiopart");
	}

	/* Per-host device cap (juvuori, #1114): a client sending more than
	 * DISKSTATS_MAXDEV drives must get at most that many RRDs, like the Linux
	 * /proc/diskstats path. Without the cap, do_diskstats_iostat() wrote one
	 * RRD per line, so the cache and the files a single client can create were
	 * unbounded. */
	{
		static char big[32768];
		size_t off;
		int k;
		char *cb;

		off = (size_t)snprintf(big, sizeof(big),
			"netbsd\ndevice  read KB/t    xfr   time     MB   write KB/t    xfr   time     MB\n");
		for (k = 0; k < DISKSTATS_MAXDEV + 44; k++)	/* 300 well-formed drives */
			off += (size_t)snprintf(big + off, sizeof(big) - off,
				"sd%d  60.29 319 0.01 18.78 0.00 0 0.01 0.00\n", k);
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
	printf("all NetBSD iostat parse checks ok\n");
	return 0;
}
