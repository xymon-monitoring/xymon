/* SPDX-License-Identifier: GPL-2.0-or-later                                  */
/*
 * tests/rrd/diskstats-solaris-harness.c
 *
 * Drives the real do_diskstats.c on a Solaris "kstat -p -c disk" section (the
 * Solaris branch of the shared [diskstats] collector), with the RRD plumbing
 * stubbed. The input is real Solaris 11.4 output captured in a VM (see the
 * dialect repo samples/diskstats/kstat/sunos-5.11). Pins:
 *   - the kstat path is chosen (dispatch on ":nwritten");
 *   - one diskio RRD per drive, with the four counters accumulated across the
 *     drive's interleaved statistic lines and flushed at the drive boundary;
 *   - rops/wops come from reads/writes and rbytes/wbytes from nread/nwritten.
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
static void val(const char *d,const char *want){ int i=written(d);
  if (i<0||strcmp(wval[i],want)){printf("FAIL: %s value '%s', want '%s'\n",d,(i<0?"(none)":wval[i]),want);fails++;}
  else printf("ok   %s = %s\n",d,wval[i]); }

int main(void)
{
	/* real Solaris 11.4 `kstat -p -c disk`, two drives, stats interleaved as
	 * kstat prints them (order differs between drives), with the OS marker. */
	char *sample =
		"sunos\n"
		"blkdev:0:blkdev0:class\tdisk\n"
		"blkdev:0:blkdev0:crtime\t7.490817776\n"
		"blkdev:0:blkdev0:nread\t243450880\n"
		"blkdev:0:blkdev0:nwritten\t371821568\n"
		"blkdev:0:blkdev0:rcnt\t0\n"
		"blkdev:0:blkdev0:reads\t6043\n"
		"blkdev:0:blkdev0:rlentime\t4.992043807\n"
		"blkdev:0:blkdev0:rtime\t2.859352562\n"
		"blkdev:0:blkdev0:writes\t7218\n"
		"blkdev:0:blkdev0:wtime\t0.001350257\n"
		"sd:0:sd0:class\tdisk\n"
		"sd:0:sd0:crtime\t13.879986119\n"
		"sd:0:sd0:nread\t290\n"
		"sd:0:sd0:nwritten\t0\n"
		"sd:0:sd0:reads\t8\n"
		"sd:0:sd0:writes\t4\n";
	char *buf = strdup(sample);

	do_diskstats_rrd("host", "diskstats", "", "", buf, (time_t)1000);
	free(buf);

	if (nw != 2) { printf("FAIL: expected 2 drives recorded, got %d\n", nw); fails++; }

	/* order: ts:rops(reads):wops(writes):rbytes(nread):wbytes(nwritten) */
	val("blkdev0", "1000:6043:7218:243450880:371821568");
	val("sd0",     "1000:8:4:290:0");

	/* Per-host device cap (juvuori, #1114): more than DISKSTATS_MAXDEV drives
	 * must yield at most that many RRDs, like the Linux path. Without the cap,
	 * do_diskstats_kstat() flushed one RRD per drive unboundedly. */
	{
		static char big[65536];
		size_t off = 0;
		int k;
		char *cb;

		for (k = 0; k < DISKSTATS_MAXDEV + 44; k++)	/* 300 well-formed drives */
			off += (size_t)snprintf(big + off, sizeof(big) - off,
				"sd:%d:sd%d:reads\t1\nsd:%d:sd%d:nwritten\t1\n", k, k, k, k);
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
	printf("all Solaris kstat parse checks ok\n");
	return 0;
}
