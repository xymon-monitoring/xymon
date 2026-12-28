/* SPDX-License-Identifier: GPL-2.0-or-later                                  */
/*
 * tests/server/alert-mail-subject-literal-harness.c
 *
 * Driver for send_alert() with a MAIL recipient, used by
 * alert-mail-subject-literal.sh: sends one red alert for "testhost" whose
 * test name is taken from the command line, so the subject it builds carries
 * that text. The MAIL program (the MAIL setting in the environment) receives
 * the subject; the test checks that the program gets it as one argument,
 * exactly as written, rather than having it re-read by a shell.
 *
 * do_alert.c is #included rather than linked, as in
 * alert-numeric-codes-harness.c: its globals and statics are what send_alert()
 * runs on.
 *
 * usage: harness <hosts.cfg> <alerts.cfg> <testname>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "do_alert.c"

int main(int argc, char *argv[])
{
	activealerts_t alert;

	if (argc < 4) {
		fprintf(stderr, "usage: %s <hosts.cfg> <alerts.cfg> <testname>\n", argv[0]);
		return 2;
	}

	load_hostnames(argv[1], NULL, get_fqdn());
	if (load_alertconfig(argv[2], (1 << COL_RED), 0) == 0) {
		fprintf(stderr, "cannot load %s\n", argv[2]);
		return 2;
	}

	memset(&alert, 0, sizeof(alert));
	alert.hostname   = strdup("testhost");
	alert.testname   = strdup(argv[3]);
	alert.location   = strdup("");
	alert.osname     = strdup("");
	alert.classname  = strdup("");
	alert.groups     = strdup("");
	snprintf(alert.ip, sizeof(alert.ip), "%s", "127.0.0.1");
	alert.pagemessage = (unsigned char *)strdup("red conn failed");
	alert.color = alert.maxcolor = COL_RED;
	alert.eventstart = alert.colorstart = getcurrenttime(NULL) - 3600;
	alert.state = A_PAGING;
	alert.cookie = 12345;

	start_alerts();
	send_alert(&alert, NULL);
	finish_alerts();
	return 0;
}
