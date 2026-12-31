/* SPDX-License-Identifier: GPL-2.0-or-later                                  */
/*
 * tests/rrd/diskstats-parse-harness.c
 *
 * Drives the real do_diskstats.c the way xymond/do_rrd.c #includes it, with the
 * RRD plumbing stubbed, and records which diskio.<device>.rrd each line would
 * create and the value string handed to it. Pins:
 *   - the field mapping: rops/wops from reads/writes completed, rbytes/wbytes
 *     from sectors read/written x 512;
 *   - whole physical disks -> diskio (sda, nvme0n1);
 *   - partitions/slices -> diskiopart (sda1, sda2, nvme0n1p1), kept (#546);
 *   - stacked md/dm -> diskiostack (md0 by major 9, dm-0 by name);
 *   - pseudo/removable devices are dropped (loop0, ram0, sr0, fd0);
 *   - an unrecognized device (unknown major and name) is logged, not trended (zed0);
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
static char lastns[256];
static char lastdev[256];
static char wns[128][256];
static char wdev[128][256];
static char wval[128][8192];
static int  nw;

static void  setupfn2(char *fmt, char *a, char *b) { (void)fmt; snprintf(lastns, sizeof(lastns), "%s", a); snprintf(lastdev, sizeof(lastdev), "%s", b); }
static void *setup_template(char *p[]) { (void)p; return (void *)1; }
static int   create_and_update_rrd(char *h, char *t, char *c, char *pp, char *cp[], void *tpl)
{ (void)h; (void)t; (void)c; (void)pp; (void)cp; (void)tpl;
  if (nw < 128) { snprintf(wns[nw], sizeof(wns[0]), "%s", lastns); snprintf(wdev[nw], sizeof(wdev[0]), "%s", lastdev); snprintf(wval[nw], sizeof(wval[0]), "%s", rrdvalues); nw++; } return 0; }
#define xfree free

#include <stdarg.h>
static void errprintf(const char *fmt, ...) { (void)fmt; } /* do_diskstats.c logs unrecognized devices */
#include "../../xymond/rrd/do_diskstats.c"

static int fails;

static int written(const char *dev)
{
	int i;
	for (i = 0; i < nw; i++) if (strcmp(wdev[i], dev) == 0) return i;
	return -1;
}

static void in_ns(const char *dev, const char *want)
{
	int i = written(dev);
	const char *got = (i < 0 ? "(none)" : wns[i]);
	if (i < 0 || strcmp(got, want) != 0) { printf("FAIL: '%s' in namespace '%s', want '%s'\n", dev, got, want); fails++; }
	else printf("ok   %s -> %s\n", dev, want);
}

static void want_dropped(const char *dev)
{
	if (written(dev) >= 0) { printf("FAIL: '%s' should have been dropped but an RRD was created\n", dev); fails++; }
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
		" 251       0 zram0 5 0 100 1 3 0 60 1 0 1 1\n"		/* compressed RAM block device -> diskio */
		" 240       0 zed0 5 0 10 0 2 0 8 0 0 0 0\n"	/* unrecognized major+name - logged, not trended */
		"   8      99 ev;l 1 0 2 0 3 0 4 0 0 0 0\n";	/* hostile name */
	char *buf = strdup(sample);

	do_diskstats_rrd("host", "diskstats", "", "", buf, (time_t)1000);
	free(buf);

	/* physical disks -> diskio */
	in_ns("sda", "diskio");
	in_ns("nvme0n1", "diskio");
	in_ns("nvme0n10", "diskio");		/* a 10th nvme, not a partition of nvme0n1 (needs the digit-'p' fix) */
	in_ns("zram0", "diskio");		/* compressed RAM block device */
	/* partitions (slices) -> diskiopart, kept (#546) */
	in_ns("sda1", "diskiopart");
	in_ns("sda2", "diskiopart");
	in_ns("nvme0n1p1", "diskiopart");
	/* stacked virtual devices -> diskiostack, never in diskio; digit-ended
	   names (dm-10, md34) must not be mistaken for partitions of dm-1 / md3 */
	in_ns("dm-0", "diskiostack");		/* device-mapper, by name */
	in_ns("dm-1", "diskiostack");
	in_ns("dm-10", "diskiostack");
	in_ns("dm-12", "diskiostack");
	in_ns("md0", "diskiostack");		/* md RAID, by major 9 */
	in_ns("md3", "diskiostack");
	in_ns("md34", "diskiostack");
	/* pseudo/removable -> dropped */
	want_dropped("loop0");
	want_dropped("ram0");
	want_dropped("sr0");
	want_dropped("fd0");
	/* unrecognized device (unknown major and name) -> logged, not trended */
	want_dropped("zed0");
	/* hostile name -> dropped, and not stored truncated */
	want_dropped("ev;l");
	want_dropped("ev");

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
