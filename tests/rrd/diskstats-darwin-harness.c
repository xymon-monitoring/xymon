/* SPDX-License-Identifier: GPL-2.0-or-later                                  */
/*
 * tests/rrd/diskstats-darwin-harness.c
 *
 * Drives the real do_diskstats.c on a macOS ioreg [diskstats] section (the
 * Darwin branch of the shared collector), RRD plumbing stubbed. The input is what
 * the client sends: tests/fixtures/diskstats-darwin-ioreg.txt, the whole output of
 * "ioreg -rc IOBlockStorageDriver -l -w0 -d 2" on macOS 26.7 with three disks,
 * blanks at the ends of its lines removed. And, for the lines that come below
 * those two levels, some of a macOS 27.0 with APFS volumes. Pins:
 *   - every disk of the whole output is recorded with its own counters, and
 *     nothing else in it is taken for one;
 *   - the Darwin path is chosen (dispatch on "Bytes (Read)");
 *   - only the physical disk's driver dict (the one with "Bytes (Read)") is
 *     used -- APFS container/volume Statistics (other keys) are skipped, and so
 *     are partition/volume BSD Names;
 *   - rops/wops/rbytes/wbytes come from Operations/Bytes (Read)/(Write), full
 *     read/write split, mapped to the whole-disk name (disk0).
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
static void dropped(const char *d){ if (written(d)>=0){printf("FAIL: '%s' should not be recorded\n",d);fails++;} else printf("ok   skipped %s\n",d);}
static void val(const char *d,const char *want){ int i=written(d);
  if (i<0||strcmp(wval[i],want)){printf("FAIL: %s value '%s', want '%s'\n",d,(i<0?"(none)":wval[i]),want);fails++;}
  else printf("ok   %s = %s\n",d,wval[i]); }

int main(int argc, char *argv[])
{
	static char whole[65536] = "darwin\n";
	FILE *fd = ((argc > 1) ? fopen(argv[1], "r") : NULL);

	if (!fd) { printf("FAIL: cannot open the sample\n"); return 1; }
	(void)fread(whole + strlen(whole), 1, sizeof(whole) - 100, fd);	/* static: ends in NULs */
	fclose(fd);
	do_diskstats_rrd("host", "diskstats", "", "", whole, (time_t)1000);
	if (nw != 3) { printf("FAIL: expected 3 disks in the whole output, got %d\n", nw); fails++; }
	val("disk0", "1000:123177:43220:2700354560:1138917376");
	val("disk3", "1000:635:0:3056128:0");
	val("disk5", "1000:82:0:311808:0");
	nw = 0;

	/* real macOS 27.0 ioreg (disk0 driver dict is one line, as -w0 gives it),
	 * then APFS noise: a volume Statistics with other keys + its BSD Name, and
	 * an APFS pair in the reverse order (BSD Name before Statistics). */
	char *sample =
		"darwin\n"
		"    |   \"Statistics\" = {\"Operations (Write)\"=6020000,\"Latency Time (Write)\"=0,\"Bytes (Read)\"=323070111744,\"Errors (Write)\"=0,\"Total Time (Read)\"=757555259707,\"Latency Time (Read)\"=0,\"Retries (Read)\"=0,\"Errors (Read)\"=0,\"Total Time (Write)\"=561251708787,\"Bytes (Write)\"=201416683520,\"Operations (Read)\"=3259252,\"Retries (Write)\"=0}\n"
		"    +-o APPLE SSD Media  <class IOMedia>\n"
		"      |   \"BSD Name\" = \"disk0\"\n"
		"      |   \"Statistics\" = {\"Bytes read from block device\"=12345,\"Calls to VNOP_READ\"=67}\n"
		"      |   \"BSD Name\" = \"disk3s3\"\n"
		"      |   \"BSD Name\" = \"disk1\"\n"
		"      |   \"Statistics\" = {\"Bytes read from block device\"=999}\n";
	char *buf = strdup(sample);

	do_diskstats_rrd("host", "diskstats", "", "", buf, (time_t)1000);
	free(buf);

	if (nw != 1) { printf("FAIL: expected 1 physical disk, got %d\n", nw); fails++; }
	dropped("disk3s3"); dropped("disk1");

	/* order: ts:rops:wops:rbytes:wbytes */
	val("disk0", "1000:3259252:6020000:323070111744:201416683520");

	/* Per-host device cap (juvuori, #1114): more than DISKSTATS_MAXDEV disks
	 * must yield at most that many RRDs, like the Linux path. Without the cap,
	 * do_diskstats_ioreg() wrote one RRD per BSD Name. */
	{
		static char big[131072];
		size_t off = 0;
		int k;
		char *cb;

		for (k = 0; k < DISKSTATS_MAXDEV + 44; k++)	/* 300 well-formed disks */
			off += (size_t)snprintf(big + off, sizeof(big) - off,
				"      \"Statistics\" = {\"Bytes (Read)\"=1,\"Bytes (Write)\"=1,\"Operations (Read)\"=1,\"Operations (Write)\"=1}\n"
				"      \"BSD Name\" = \"disk%d\"\n", k);
		cb = strdup(big);
		nw = 0; ncreate = 0;
		do_diskstats_rrd("host", "diskstats", "", "", cb, (time_t)3000);
		free(cb);
		if (ncreate != DISKSTATS_MAXDEV) {
			printf("FAIL: device cap: %d RRDs created from 300 disks, want %d\n", ncreate, DISKSTATS_MAXDEV);
			fails++;
		} else printf("ok   device cap %d\n", ncreate);
	}

	if (fails) { printf("%d check(s) FAILED\n", fails); return 1; }
	printf("all macOS ioreg parse checks ok\n");
	return 0;
}
