/* SPDX-License-Identifier: GPL-2.0-or-later                                  */
/*
 * tests/rrd/diskstats-parse-harness.c
 *
 * Drives the real do_diskstats.c the way xymond/do_rrd.c #includes it, with the
 * RRD plumbing stubbed, and records which diskio.<device>.rrd each line would
 * create and the value string handed to it. Pins:
 *   - the field mapping: rops/wops from reads/writes completed, rbytes/wbytes
 *     from sectors read/written x 512;
 *   - whole disks are kept (sda, nvme0n1, dm-0, md0);
 *   - partitions are dropped (sda1, sda2, nvme0n1p1);
 *   - pseudo/removable devices are dropped (loop0, ram0, sr0, fd0);
 *   - a device name outside [A-Za-z0-9_-] is dropped (not turned into a file);
 *   - the leading OS-name marker line is ignored.
 *
 * Built under AddressSanitizer/UBSan by the runner.
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <time.h>

/* --- stub the RRD plumbing do_diskstats.c calls (real versions in do_rrd.c) --- */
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

#include "../../xymond/rrd/do_diskstats.c"

static int fails;

static int written(const char *dev)
{
	int i;
	for (i = 0; i < nw; i++) if (strcmp(wdev[i], dev) == 0) return i;
	return -1;
}

static void want_kept(const char *dev)
{
	if (written(dev) < 0) { printf("FAIL: whole disk '%s' was not recorded\n", dev); fails++; }
	else printf("ok   kept %s\n", dev);
}

static void want_dropped(const char *dev)
{
	if (written(dev) >= 0) { printf("FAIL: '%s' should have been dropped but a diskio RRD was created\n", dev); fails++; }
	else printf("ok   dropped %s\n", dev);
}

int main(void)
{
	/* major minor name  rd_ios rd_merges rd_sec rd_ticks  wr_ios wr_merges wr_sec wr_ticks  iopgr tot rq */
	char *sample =
		"linux\n"					/* OS marker - ignored */
		"   8       0 sda 100 0 2000 7 50 0 800 9 0 11 12\n"
		"   8       1 sda1 10 0 200 1 5 0 80 1 0 1 1\n"
		"   8       2 sda2 10 0 200 1 5 0 80 1 0 1 1\n"
		" 259       0 nvme0n1 300 0 6000 7 200 0 4000 9 0 1 1\n"
		" 259       1 nvme0n1p1 3 0 60 1 2 0 40 1 0 1 1\n"
		"   7       0 loop0 1 0 2 0 0 0 0 0 0 0 0\n"
		"   1       0 ram0 1 0 2 0 0 0 0 0 0 0 0\n"
		"  11       0 sr0 1 0 2 0 0 0 0 0 0 0 0\n"
		"   2       0 fd0 1 0 2 0 0 0 0 0 0 0 0\n"
		" 253       0 dm-0 70 0 1400 7 40 0 640 9 0 1 1\n"
		"   9       0 md0 70 0 1400 7 40 0 640 9 0 1 1\n"
		" 259      16 nvme0n10 5 0 100 1 3 0 60 1 0 1 1\n"	/* a 10th nvme, not a partition of nvme0n1 */
		" 253       1 dm-1 5 0 100 1 3 0 60 1 0 1 1\n"
		" 253      10 dm-10 5 0 100 1 3 0 60 1 0 1 1\n"		/* not a partition of dm-1 */
		" 253      12 dm-12 5 0 100 1 3 0 60 1 0 1 1\n"
		"   9       3 md3 5 0 100 1 3 0 60 1 0 1 1\n"
		"   9      34 md34 5 0 100 1 3 0 60 1 0 1 1\n"		/* not a partition of md3 */
		"   8      99 ev;l 1 0 2 0 3 0 4 0 0 0 0\n";	/* hostile name */
	char *buf = strdup(sample);

	do_diskstats_rrd("host", "diskstats", "", "", buf, (time_t)1000);
	free(buf);

	want_kept("sda");
	want_kept("nvme0n1");
	want_kept("dm-0");
	want_kept("md0");
	/* whole devices whose number begins with another device's number must not
	   be mistaken for partitions (a digit-ended name needs a 'p' first) */
	want_kept("nvme0n10");
	want_kept("dm-1");
	want_kept("dm-10");
	want_kept("dm-12");
	want_kept("md3");
	want_kept("md34");
	want_dropped("sda1");
	want_dropped("sda2");
	want_dropped("nvme0n1p1");
	want_dropped("loop0");
	want_dropped("ram0");
	want_dropped("sr0");
	want_dropped("fd0");
	want_dropped("ev;l");
	want_dropped("ev");			/* the sanitiser must not store a truncated name either */

	/* field mapping: sda rd_ios=100 wr_ios=50 rd_sec=2000 wr_sec=800
	 * -> 1000:rops:wops:rbytes:wbytes = 1000:100:50:1024000:409600 */
	{
		int i = written("sda");
		const char *want = "1000:100:50:1024000:409600";
		if (i < 0 || strcmp(wval[i], want) != 0) {
			printf("FAIL: sda value '%s', want '%s'\n", (i < 0 ? "(none)" : wval[i]), want);
			fails++;
		} else printf("ok   sda value %s\n", wval[i]);
	}

	if (fails) { printf("%d check(s) FAILED\n", fails); return 1; }
	printf("all diskstats parse/filter checks ok\n");
	return 0;
}
