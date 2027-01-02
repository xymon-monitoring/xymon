/*----------------------------------------------------------------------------*/
/* Xymon RRD handler module.                                                  */
/*                                                                            */
/* Per-device disk I/O on Linux, from the client's raw /proc/diskstats sent   */
/* in the [diskstats] section (#546), one RRD per device with cumulative       */
/* counters stored as DERIVE. Devices are routed by type+name so overlapping   */
/* layers are never summed: whole disks to diskio, partitions to diskiopart,   */
/* stacked md/dm (RAID/LVM) to diskiostack; pseudo devices are dropped.        */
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

/* ramN, loopN, fdN (floppy), srN/cdN (optical) carry no useful disk I/O. */
static int diskstats_is_pseudo(const char *n)
{
	static const char *pfx[] = { "ram", "loop", "fd", "sr", "cd", NULL };
	int i;

	for (i = 0; pfx[i]; i++) {
		size_t l = strlen(pfx[i]);
		if ((strncmp(n, pfx[i], l) == 0) && isdigit((int)n[l])) return 1;
	}
	return 0;
}

/* A NetBSD GPT wedge (dk0, dk1, ...) is a slice of a parent disk (ld0, sd0,
   ...) that "iostat -x -I" lists as its own row, so its I/O is already counted
   in that parent's row. Keep wedges, but store them under a separate
   "diskiopart" namespace so a whole disk and its wedges are never summed
   together on one graph. The name
   is the device class, not a guess: dk<digit> is always a dkwedge. */
static int diskstats_is_wedge(const char *n)
{
	return (strncmp(n, "dk", 2) == 0) && isdigit((int)n[2]);
}

/* NetBSD/BSD "iostat -x -I": one line per drive, every drive listed, e.g.
 *   device  read KB/t  xfr  time  MB  write KB/t  xfr  time  MB
 * With -I, "xfr" is cumulative transfers and "MB" cumulative megabytes, used
 * as the DERIVE counters. MB is a 2-decimal float, so bytes are coarser than
 * Linux's exact sectors. iostat lists whole drives and GPT wedges but not
 * partitions, so the only names dropped are the cd/fd pseudo-devices; wedges
 * are kept in the diskiopart namespace (above) rather than diskio.
 */
static int do_diskstats_iostat(char *hostname, char *testname, char *classname, char *pagepaths, char *msg, time_t tstamp)
{
	char *bol, *eoln;
	int ndev = 0;

	if (diskstats_tpl == NULL) diskstats_tpl = setup_template(diskstats_params);

	bol = msg;
	while (bol && *bol && ndev < DISKSTATS_MAXDEV) {
		char dev[DISKSTATS_NAMEMAX];
		double rkbt, rtime, rmb, wkbt, wtime, wmb;
		unsigned long long rxfr, wxfr;

		eoln = strchr(bol, '\n'); if (eoln) *eoln = '\0';

		if ((sscanf(bol, "%63s %lf %llu %lf %lf %lf %llu %lf %lf",
			    dev, &rkbt, &rxfr, &rtime, &rmb, &wkbt, &wxfr, &wtime, &wmb) == 9)
		    && diskstats_name_ok(dev) && !diskstats_is_pseudo(dev)) {
			unsigned long long rbytes = (unsigned long long)(rmb * 1048576.0 + 0.5);
			unsigned long long wbytes = (unsigned long long)(wmb * 1048576.0 + 0.5);
			char *ns = diskstats_is_wedge(dev) ? "diskiopart" : "diskio";

			setupfn2("%s.%s.rrd", ns, dev);
			snprintf(rrdvalues, sizeof(rrdvalues), "%d:%llu:%llu:%llu:%llu",
				 (int)tstamp, rxfr, wxfr, rbytes, wbytes);
			create_and_update_rrd(hostname, testname, classname, pagepaths, diskstats_params, diskstats_tpl);
			ndev++;
		}

		if (eoln) { *eoln = '\n'; bol = eoln + 1; } else bol = NULL;
	}
	return 0;
}

/* FreeBSD passthrough (passN) and memory disks (mdN) are not real drives; kept
 * out of the shared pseudo list because Linux's mdN is a real RAID array. */
static int diskstats_is_freebsd_pseudo(const char *n)
{
	return ((strncmp(n, "pass", 4) == 0 && isdigit((int)n[4])) ||
		(strncmp(n, "md", 2) == 0   && isdigit((int)n[2])));
}

/* FreeBSD "iostat -x -I": one row per drive, every drive listed, e.g.
 *   device   r/i   w/i   kr/i   kw/i qlen tsvc_t/i sb/i
 * With -I these are totals since boot: r/i and w/i are transfer counts and
 * kr/i and kw/i are kilobytes, so they feed the DERIVE counters directly
 * (bytes = KB x 1024). iostat is per drive, not per partition; the cd/fd
 * pseudo-devices and FreeBSD's pass/md are dropped. The columns are floats
 * even for counts, so each is read as one and rounded. */
static int do_diskstats_freebsd(char *hostname, char *testname, char *classname, char *pagepaths, char *msg, time_t tstamp)
{
	char *bol, *eoln;
	int ndev = 0;

	if (diskstats_tpl == NULL) diskstats_tpl = setup_template(diskstats_params);

	bol = msg;
	while (bol && *bol && ndev < DISKSTATS_MAXDEV) {
		char dev[DISKSTATS_NAMEMAX];
		double ri, wi, kri, kwi;

		eoln = strchr(bol, '\n'); if (eoln) *eoln = '\0';

		if ((sscanf(bol, "%63s %lf %lf %lf %lf", dev, &ri, &wi, &kri, &kwi) == 5)
		    && diskstats_name_ok(dev) && !diskstats_is_pseudo(dev)
		    && !diskstats_is_freebsd_pseudo(dev)) {
			unsigned long long rbytes = (unsigned long long)(kri * 1024.0 + 0.5);
			unsigned long long wbytes = (unsigned long long)(kwi * 1024.0 + 0.5);

			setupfn2("%s.%s.rrd", "diskio", dev);
			snprintf(rrdvalues, sizeof(rrdvalues), "%d:%llu:%llu:%llu:%llu",
				 (int)tstamp, (unsigned long long)(ri + 0.5), (unsigned long long)(wi + 0.5), rbytes, wbytes);
			create_and_update_rrd(hostname, testname, classname, pagepaths, diskstats_params, diskstats_tpl);
			ndev++;
		}

		if (eoln) { *eoln = '\n'; bol = eoln + 1; } else bol = NULL;
	}
	return 0;
}

/* One drive's diskio row from the counters accumulated for it. */
static int do_diskstats_kstat_flush(char *hostname, char *testname, char *classname, char *pagepaths,
				     time_t tstamp, char *dev, unsigned long long reads,
				     unsigned long long writes, unsigned long long nread,
				     unsigned long long nwritten)
{
	if (!*dev || !diskstats_name_ok(dev) || diskstats_is_pseudo(dev)) return 0;
	setupfn2("%s.%s.rrd", "diskio", dev);
	snprintf(rrdvalues, sizeof(rrdvalues), "%d:%llu:%llu:%llu:%llu",
		 (int)tstamp, reads, writes, nread, nwritten);
	create_and_update_rrd(hostname, testname, classname, pagepaths, diskstats_params, diskstats_tpl);
	return 1;
}

/* Solaris "kstat -p -c disk": lines "module:instance:name:statistic\tvalue",
 * the disk-class kstats. We want the cumulative counters reads/writes (ops)
 * and nread/nwritten (bytes), which feed the DERIVE datasets directly. kstat
 * groups a drive's statistics together and enumerates every disk regardless of
 * zfs or slices, so we accumulate the four counters per drive and flush when the
 * drive name changes. Non-counter lines (class, crtime, the *time floats) do not
 * parse as "<name>:<stat>\t<integer>" we care about and are ignored. */
static int do_diskstats_kstat(char *hostname, char *testname, char *classname, char *pagepaths, char *msg, time_t tstamp)
{
	char *bol, *eoln;
	char cur[DISKSTATS_NAMEMAX];
	unsigned long long reads = 0, writes = 0, nread = 0, nwritten = 0;
	int have = 0, ndev = 0;

	if (diskstats_tpl == NULL) diskstats_tpl = setup_template(diskstats_params);
	cur[0] = '\0';

	bol = msg;
	while (bol && *bol && ndev < DISKSTATS_MAXDEV) {
		char dev[DISKSTATS_NAMEMAX], stat[64];
		unsigned long long val;

		eoln = strchr(bol, '\n'); if (eoln) *eoln = '\0';

		if (sscanf(bol, "%*[^:]:%*[^:]:%63[^:]:%63[^\t ]%*[ \t]%llu", dev, stat, &val) == 3) {
			if (have && strcmp(dev, cur) != 0) {
				ndev += do_diskstats_kstat_flush(hostname, testname, classname, pagepaths, tstamp,
							 cur, reads, writes, nread, nwritten);
				reads = writes = nread = nwritten = 0; have = 0;
			}
			strncpy(cur, dev, sizeof(cur)-1); cur[sizeof(cur)-1] = '\0';
			if      (strcmp(stat, "reads")    == 0) { reads = val;    have = 1; }
			else if (strcmp(stat, "writes")   == 0) { writes = val;   have = 1; }
			else if (strcmp(stat, "nread")    == 0) { nread = val;    have = 1; }
			else if (strcmp(stat, "nwritten") == 0) { nwritten = val; have = 1; }
		}

		if (eoln) { *eoln = '\n'; bol = eoln + 1; } else bol = NULL;
	}
	if (have && ndev < DISKSTATS_MAXDEV) do_diskstats_kstat_flush(hostname, testname, classname, pagepaths, tstamp,
					   cur, reads, writes, nread, nwritten);
	return 0;
}

/* OpenBSD "iostat -D -I" reports combined read+write per drive (no CLI splits
 * them), so its totals go to a separate 2-dataset graph, not diskio. */
static char *diskiocomb_params[] = { "DS:ops:DERIVE:600:0:U", "DS:bytes:DERIVE:600:0:U", NULL };
static void *diskiocomb_tpl = NULL;

/* OpenBSD "iostat -D -I" is columnar: a row of drive names, a repeated
 * "KB xfr time" sub-header, then one totals row with three fields per drive
 * (KB total, xfr transfers, time). We record ops = xfr and bytes = KB x 1024 as
 * diskiocomb.<drive>.rrd. cd/fd pseudo-devices are dropped. Only the single -I
 * block is handled (the common few-disk case; no column wrapping). */
static int do_diskstats_openbsd(char *hostname, char *testname, char *classname, char *pagepaths, char *msg, time_t tstamp)
{
	char *bol, *eoln;
	char *line[32];
	char *devs[DISKSTATS_MAXDEV], *val[DISKSTATS_MAXDEV * 3];
	int nl = 0, nd = 0, nv = 0, h, i;
	char *p;

	if (diskiocomb_tpl == NULL) diskiocomb_tpl = setup_template(diskiocomb_params);

	bol = msg;
	while (bol && *bol && nl < 32) {
		eoln = strchr(bol, '\n'); if (eoln) *eoln = '\0';
		line[nl++] = bol;
		bol = eoln ? eoln + 1 : NULL;
	}

	/* the sub-header line carries "xfr time"; names are above it, totals below */
	for (h = 0; h < nl; h++) if (strstr(line[h], "xfr") && strstr(line[h], "time")) break;
	if (h == 0 || h + 1 >= nl) return 0;

	for (p = strtok(line[h-1], " \t"); p && nd < DISKSTATS_MAXDEV;       p = strtok(NULL, " \t")) devs[nd++] = p;
	for (p = strtok(line[h+1], " \t"); p && nv < DISKSTATS_MAXDEV * 3;   p = strtok(NULL, " \t")) val[nv++]  = p;

	for (i = 0; i < nd && (i*3 + 1) < nv; i++) {
		unsigned long long ops, bytes;
		if (!diskstats_name_ok(devs[i]) || diskstats_is_pseudo(devs[i])) continue;
		ops   = (unsigned long long)(strtod(val[i*3 + 1], NULL) + 0.5);
		bytes = (unsigned long long)(strtod(val[i*3 + 0], NULL) * 1024.0 + 0.5);
		setupfn2("%s.%s.rrd", "diskiocomb", devs[i]);
		snprintf(rrdvalues, sizeof(rrdvalues), "%d:%llu:%llu", (int)tstamp, ops, bytes);
		create_and_update_rrd(hostname, testname, classname, pagepaths, diskiocomb_params, diskiocomb_tpl);
	}
	return 0;
}

/* macOS: "ioreg -rc IOBlockStorageDriver -l -w0 -d 2". The physical disk's driver
 * publishes a Statistics dict carrying "Bytes (Read)". APFS containers/volumes,
 * further down than that command goes, publish a different one (keys like "Bytes
 * read from block device"), which we skip. The whole-disk "BSD Name" (disk0) is the first BSD Name after that
 * dict. Counters are cumulative, so they feed the DERIVE datasets directly. */
static unsigned long long ioreg_stat(const char *line, const char *key)
{
	char *p = strstr(line, key);
	return p ? strtoull(p + strlen(key), NULL, 10) : 0;
}

static int do_diskstats_ioreg(char *hostname, char *testname, char *classname, char *pagepaths, char *msg, time_t tstamp)
{
	char *bol, *eoln, *p;
	unsigned long long rops = 0, wops = 0, rbytes = 0, wbytes = 0;
	int pending = 0, ndev = 0;

	if (diskstats_tpl == NULL) diskstats_tpl = setup_template(diskstats_params);

	bol = msg;
	while (bol && *bol && ndev < DISKSTATS_MAXDEV) {
		eoln = strchr(bol, '\n'); if (eoln) *eoln = '\0';

		if (strstr(bol, "\"Bytes (Read)\"=")) {
			rbytes = ioreg_stat(bol, "\"Bytes (Read)\"=");
			wbytes = ioreg_stat(bol, "\"Bytes (Write)\"=");
			rops   = ioreg_stat(bol, "\"Operations (Read)\"=");
			wops   = ioreg_stat(bol, "\"Operations (Write)\"=");
			pending = 1;
		}
		else if (pending && (p = strstr(bol, "\"BSD Name\" = \"")) != NULL) {
			char dev[DISKSTATS_NAMEMAX];
			int i = 0;
			p += strlen("\"BSD Name\" = \"");
			while (*p && *p != '"' && i < (int)sizeof(dev) - 1) dev[i++] = *p++;
			dev[i] = '\0';
			if (diskstats_name_ok(dev) && !diskstats_is_pseudo(dev)) {
				setupfn2("%s.%s.rrd", "diskio", dev);
				snprintf(rrdvalues, sizeof(rrdvalues), "%d:%llu:%llu:%llu:%llu",
					 (int)tstamp, rops, wops, rbytes, wbytes);
				create_and_update_rrd(hostname, testname, classname, pagepaths, diskstats_params, diskstats_tpl);
				ndev++;
			}
			pending = 0;
		}

		if (eoln) { *eoln = '\n'; bol = eoln + 1; } else bol = NULL;
	}
	return 0;
}

/* Linux stacked virtual devices: md RAID arrays (major 9, fixed) and
   device-mapper -- LVM, dm-crypt, multipath (dm-N). device-mapper's major is
   allocated dynamically, so it is matched by name; md by its fixed major.
   Their I/O overlaps the physical members, so they go to the diskiostack
   namespace, never summed with the physical devices in diskio (#546). */
static int diskstats_is_stacked(const char *n, unsigned int major)
{
	if (major == 9) return 1;
	return (strncmp(n, "dm-", 3) == 0) && isdigit((int)n[3]);
}

/* Linux whole physical disks, by name. A partition (a slice) is caught
   separately; a device that is neither pseudo, stacked, a partition, nor a
   known physical name is logged rather than trended, so the list below can grow
   as unfamiliar real devices surface in the log instead of vanishing. */
static int diskstats_is_phys(const char *n)
{
	if ((n[0]=='s' || n[0]=='h' || n[0]=='v') && n[1]=='d' && isalpha((int)n[2])) return 1; /* sd/hd/vd */
	if (strncmp(n, "xvd", 3)    == 0 && isalpha((int)n[3])) return 1;                        /* Xen */
	if (strncmp(n, "nvme", 4)   == 0 && isdigit((int)n[4])) return 1;
	if (strncmp(n, "mmcblk", 6) == 0 && isdigit((int)n[6])) return 1;
	if (strncmp(n, "zram", 4)   == 0 && isdigit((int)n[4])) return 1;                        /* compressed RAM block dev */
	if (strncmp(n, "nbd", 3)    == 0 && isdigit((int)n[3])) return 1;
	if (strncmp(n, "dasd", 4)   == 0 && isalpha((int)n[4])) return 1;                        /* s390 */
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
	unsigned int maj[DISKSTATS_MAXDEV];
	unsigned long long rops[DISKSTATS_MAXDEV], wops[DISKSTATS_MAXDEV];
	unsigned long long rbytes[DISKSTATS_MAXDEV], wbytes[DISKSTATS_MAXDEV];
	int ndev = 0, i, j;
	char *bol, *eoln;

	/* NetBSD and the other BSDs send "iostat -x -I" here, not /proc/diskstats. */
	if (strstr(msg, ":nwritten"))
		return do_diskstats_kstat(hostname, testname, classname, pagepaths, msg, tstamp);
	if (strstr(msg, "kr/i"))
		return do_diskstats_freebsd(hostname, testname, classname, pagepaths, msg, tstamp);
	if (strstr(msg, "read KB/t"))
		return do_diskstats_iostat(hostname, testname, classname, pagepaths, msg, tstamp);
	if (strstr(msg, "xfr time"))
		return do_diskstats_openbsd(hostname, testname, classname, pagepaths, msg, tstamp);
	if (strstr(msg, "Bytes (Read)"))
		return do_diskstats_ioreg(hostname, testname, classname, pagepaths, msg, tstamp);

	if (diskstats_tpl == NULL) diskstats_tpl = setup_template(diskstats_params);

	/* Pass 1: collect every usable device line. */
	bol = msg;
	while (bol && *bol && (ndev < DISKSTATS_MAXDEV)) {
		char dev[DISKSTATS_NAMEMAX];
		unsigned int major;
		unsigned long long rdio, rdsec, wrio, wrsec;

		eoln = strchr(bol, '\n'); if (eoln) *eoln = '\0';

		if ((sscanf(bol, "%u %*u %63s %llu %*llu %llu %*llu %llu %*llu %llu",
			    &major, dev, &rdio, &rdsec, &wrio, &wrsec) == 6)
		    && diskstats_name_ok(dev) && !diskstats_is_pseudo(dev)) {
			maj[ndev]    = major;
			names[ndev]  = strdup(dev);
			rops[ndev]   = rdio;
			wops[ndev]   = wrio;
			rbytes[ndev] = rdsec * 512ULL;
			wbytes[ndev] = wrsec * 512ULL;
			ndev++;
		}

		if (eoln) { *eoln = '\n'; bol = eoln + 1; } else bol = NULL;
	}

	/* Pass 2: route each device to a namespace so overlapping layers are never
	   summed into one total (#546): stacked virtual devices (md, dm/LVM) to
	   diskiostack, slices (partitions) to diskiopart, whole physical disks to
	   diskio. A device matching none of these is logged, not trended, so a real
	   disk with an unfamiliar name surfaces instead of vanishing. A partition is
	   a name whose parent disk is also listed, the rest an optional 'p' then
	   digits -- sda1 of sda, nvme0n1p1 of nvme0n1, mmcblk0p1 of mmcblk0. */
	for (i = 0; i < ndev; i++) {
		const char *ns;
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

		if      (diskstats_is_stacked(names[i], maj[i])) ns = "diskiostack";
		else if (partition)                              ns = "diskiopart";
		else if (diskstats_is_phys(names[i]))            ns = "diskio";
		else {
			errprintf("diskstats: unrecognized device '%s' (major %u), not trended\n",
				  names[i], maj[i]);
			continue;
		}

		setupfn2("%s.%s.rrd", (char *)ns, names[i]);
		snprintf(rrdvalues, sizeof(rrdvalues), "%d:%llu:%llu:%llu:%llu",
			 (int)tstamp, rops[i], wops[i], rbytes[i], wbytes[i]);
		create_and_update_rrd(hostname, testname, classname, pagepaths, diskstats_params, diskstats_tpl);
	}

	for (i = 0; i < ndev; i++) xfree(names[i]);
	return 0;
}
