/*----------------------------------------------------------------------------*/
/* Xymon RRD handler module.                                                  */
/*                                                                            */
/* Per-device disk I/O on Linux, from the client's raw /proc/diskstats sent   */
/* in the [diskstats] section (#546). One RRD per whole disk, cumulative      */
/* counters stored as DERIVE so the rate is computed from the deltas.         */
/*                                                                            */
/* This program is released under the GNU General Public License (GPL),       */
/* version 2. See the file "COPYING" for details.                             */
/*                                                                            */
/*----------------------------------------------------------------------------*/

static char diskstats_rcsid[] = "$Id$";

/* reads/writes completed, and bytes read/written (sectors * 512). */
static char *diskstats_params[] = { "DS:rops:DERIVE:600:0:U",
				    "DS:wops:DERIVE:600:0:U",
				    "DS:rbytes:DERIVE:600:0:U",
				    "DS:wbytes:DERIVE:600:0:U",
				    NULL };
static void *diskstats_tpl = NULL;

/* A device name becomes part of a filename, and the client is not trusted:
   keep it short and to a safe set. At most this many devices per host, which
   also bounds the RRD files and the (permanent) update-cache entries a single
   client can create. */
#define DISKSTATS_MAXDEV  256
#define DISKSTATS_NAMEMAX 64

static int diskstats_name_ok(const char *n)
{
	int i;

	if (!*n || (strlen(n) >= DISKSTATS_NAMEMAX)) return 0;
	for (i = 0; n[i]; i++) {
		if (!(isalnum((int)n[i]) || (n[i] == '_') || (n[i] == '-'))) return 0;
	}
	return 1;
}

/* ramN, loopN, fdN (floppy) and srN (optical) carry no useful disk I/O. */
static int diskstats_is_pseudo(const char *n)
{
	static const char *pfx[] = { "ram", "loop", "fd", "sr", NULL };
	int i;

	for (i = 0; pfx[i]; i++) {
		size_t l = strlen(pfx[i]);
		if ((strncmp(n, pfx[i], l) == 0) && isdigit((int)n[l])) return 1;
	}
	return 0;
}

int do_diskstats_rrd(char *hostname, char *testname, char *classname, char *pagepaths, char *msg, time_t tstamp)
{
	/*
	 * /proc/diskstats, one line per device:
	 *   major minor name  rd_ios rd_merges rd_sec rd_ticks  wr_ios wr_merges wr_sec wr_ticks  ...
	 * Sectors are 512 bytes by the kernel's convention, whatever the disk's
	 * physical sector size. Lines that are not in this shape (a leading
	 * OS-name marker, a blank line) do not match and are skipped.
	 */
	char *names[DISKSTATS_MAXDEV];
	unsigned long long rops[DISKSTATS_MAXDEV], wops[DISKSTATS_MAXDEV];
	unsigned long long rbytes[DISKSTATS_MAXDEV], wbytes[DISKSTATS_MAXDEV];
	int ndev = 0, i, j;
	char *bol, *eoln;

	if (diskstats_tpl == NULL) diskstats_tpl = setup_template(diskstats_params);

	/* Pass 1: collect every usable device line. */
	bol = msg;
	while (bol && *bol && (ndev < DISKSTATS_MAXDEV)) {
		char dev[DISKSTATS_NAMEMAX];
		unsigned long long rdio, rdsec, wrio, wrsec;

		eoln = strchr(bol, '\n'); if (eoln) *eoln = '\0';

		if ((sscanf(bol, "%*u %*u %63s %llu %*llu %llu %*llu %llu %*llu %llu",
			    dev, &rdio, &rdsec, &wrio, &wrsec) == 5)
		    && diskstats_name_ok(dev) && !diskstats_is_pseudo(dev)) {
			names[ndev]  = strdup(dev);
			rops[ndev]   = rdio;
			wops[ndev]   = wrio;
			rbytes[ndev] = rdsec * 512ULL;
			wbytes[ndev] = wrsec * 512ULL;
			ndev++;
		}

		if (eoln) { *eoln = '\n'; bol = eoln + 1; } else bol = NULL;
	}

	/* Pass 2: store whole disks only. A name is a partition when another
	   collected name is a prefix of it and the rest is an optional 'p' then
	   digits -- sda1 of sda, nvme0n1p1 of nvme0n1, mmcblk0p1 of mmcblk0.
	   A device with no such parent (a whole disk, dm-N, md-N) is kept. */
	for (i = 0; i < ndev; i++) {
		int partition = 0;

		for (j = 0; (j < ndev) && !partition; j++) {
			size_t l;
			const char *rest;

			if (j == i) continue;
			l = strlen(names[j]);
			if ((l >= strlen(names[i])) || (strncmp(names[i], names[j], l) != 0)) continue;

			/*
			 * names[i] starts with the `l` characters of names[j]. If names[j]
			 * ends on a digit the kernel prepends 'p' before any partition number
			 * (nvme0n1p1 of nvme0n1), so without a 'p' there names[i] is a separate
			 * device, not a partition -- dm-10 is not a partition of dm-1.
			 */
			rest = names[i] + l;
			if (*rest != 'p') {
				if (isdigit((int)names[j][l-1])) continue;	/* digit-ended parent needs the 'p' */
			} else {
				rest++;
			}
			if (!*rest) continue;
			partition = 1;
			while (*rest) { if (!isdigit((int)*rest)) { partition = 0; break; } rest++; }
		}
		if (partition) continue;

		setupfn2("%s.%s.rrd", "diskio", names[i]);
		snprintf(rrdvalues, sizeof(rrdvalues), "%d:%llu:%llu:%llu:%llu",
			 (int)tstamp, rops[i], wops[i], rbytes[i], wbytes[i]);
		create_and_update_rrd(hostname, testname, classname, pagepaths, diskstats_params, diskstats_tpl);
	}

	for (i = 0; i < ndev; i++) xfree(names[i]);
	return 0;
}
