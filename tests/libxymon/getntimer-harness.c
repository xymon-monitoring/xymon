/* SPDX-License-Identifier: GPL-2.0-or-later                                  */
/*
 * tests/libxymon/getntimer-harness.c
 *
 * #includes the real lib/timing.c with the system's clocks replaced by three
 * that cannot be mistaken for each other, and checks which one getntimer()
 * and gettimer() report. Run by tests/libxymon/getntimer.sh.
 */
#include <sys/types.h>
#include <sys/time.h>
#include <time.h>
#include <stdio.h>
#include <string.h>

#define MONO 1000		/* CLOCK_MONOTONIC: seconds since boot */
#define REAL 2000000000		/* CLOCK_REALTIME */
#define TOFD 1900000000		/* gettimeofday() */

static int fail_mono = 0, fail_real = 0;

#ifdef CLOCK_MONOTONIC
static int harness_clock_gettime(clockid_t id, struct timespec *ts)
{
	if (id == CLOCK_MONOTONIC) {
		if (fail_mono) return -1;
		ts->tv_sec = MONO; ts->tv_nsec = 1;
	}
	else {
		if (fail_real) return -1;
		ts->tv_sec = REAL; ts->tv_nsec = 2;
	}
	return 0;
}
#define clock_gettime harness_clock_gettime
#endif

static int harness_gettimeofday(struct timeval *tv, void *tz)
{
	(void)tz;
	tv->tv_sec = TOFD; tv->tv_usec = 3;
	return 0;
}
#define gettimeofday harness_gettimeofday

#include "timing.c"

static int fails = 0;

static void check(const char *what, long sec, long nsec)
{
	struct timespec ts;

	memset(&ts, 0, sizeof(ts));
	getntimer(&ts);
	if (((long)ts.tv_sec != sec) || ((long)ts.tv_nsec != nsec)) {
		printf("%s: getntimer() gave %ld.%09ld, expected %ld.%09ld\n",
		       what, (long)ts.tv_sec, (long)ts.tv_nsec, sec, nsec);
		fails++;
	}
}

int main(void)
{
#ifndef CLOCK_MONOTONIC
	return 77;
#else
	struct timespec ts;

	check("monotonic clock available", MONO, 1);
	getntimer(&ts);
	if (ts.tv_sec != gettimer()) {
		printf("getntimer() and gettimer() read different clocks: %ld and %ld\n",
		       (long)ts.tv_sec, (long)gettimer());
		fails++;
	}
	fail_mono = 1;
	check("monotonic clock fails", REAL, 2);
	fail_real = 1;
	check("both clocks fail", TOFD, 3000);

	return fails ? 1 : 0;
#endif
}
