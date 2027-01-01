/*----------------------------------------------------------------------------*/
/* Xymon message daemon.                                                      */
/*                                                                            */
/* This is the master daemon, xymond.                                         */
/*                                                                            */
/* This is a daemon that implements the Big Brother network protocol, with    */
/* additional protocol items implemented for Xymon.                           */
/*                                                                            */
/* This daemon maintains the full state of the Xymon system in memory,        */
/* eliminating the need for file-based storage of e.g. status logs. The web   */
/* frontend programs (xymongen, combostatus, hostsvc.cgi etc) can retrieve    */
/* current statuslogs from this daemon to build the Xymon webpages. However,  */
/* a "plugin" mechanism is also implemented to allow "worker modules" to      */
/* pickup various types of events that occur in the system. This allows       */
/* such modules to e.g. maintain the standard Xymon file-based storage, or    */
/* implement history logging or RRD database updates. This plugin mechanism   */
/* uses System V IPC mechanisms for a high-performance/low-latency communi-   */
/* cation between  xymond and the worker modules - under no circumstances     */
/* should the daemon be tasked with storing data to a low-bandwidth channel.  */
/*                                                                            */
/* Copyright (C) 2004-2011 Henrik Storner <henrik@hswn.dk>                    */
/*                                                                            */
/* This program is released under the GNU General Public License (GPL),       */
/* version 2. See the file "COPYING" for details.                             */
/*                                                                            */
/*----------------------------------------------------------------------------*/

static char rcsid[] = "$Id$";

#include <limits.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#ifdef HAVE_SYS_SELECT_H
#include <sys/select.h>         /* Someday I'll move to GNU Autoconf for this ... */
#endif
#include <poll.h>
#include <errno.h>
#include <sys/resource.h>
#include <unistd.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdio.h>
#include <netdb.h>
#include <ctype.h>
#include <signal.h>
#include <time.h>

#include <sys/ipc.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <sys/wait.h>
#include <sys/msg.h>

#include "libxymon.h"
#include "../lib/xymontls.h"

#define DISABLED_UNTIL_OK -1
#define HOSTDATASAVE_DEFAULT_TTL 30
#define HOSTDATASAVE_MAX_TTL 1440

/*
 * The absolute maximum size we'll grow our buffers to accommodate an incoming message.
 * This is really just an upper bound to squash the bad guys trying to data-flood us. 
 */
#define MAX_XYMON_INBUFSZ (64*1024*1024)	/* 64 MB */

/* The initial size of an input buffer. Make this large enough for most traffic. */
#define XYMON_INBUF_INITIAL   (128*1024)
#define ACCEPT_PER_PASS 128		/* New connections taken from one listener per pass */

/* How much the input buffer grows per re-allocation */
#define XYMON_INBUF_INCREMENT (32*1024)

/* How long to keep an ack after the status has recovered */
#define ACKCLEARDELAY 720 /* 12 minutes */

/* How long messages are good for (by default) before going purple - minutes */
#define DEFAULT_VALIDITY 30

#define DEFAULT_PURPLE_INTERVAL 60
int purplecheckinterval = DEFAULT_PURPLE_INTERVAL; /* Seconds - check for purples every 60s */

#define DEFAULT_STATS_INTERVAL (5*60)
int statsinterval = DEFAULT_STATS_INTERVAL;	/* Seconds - report xymond status every 5m */

/* How long are sub-client messages valid */
#define MAX_SUBCLIENT_LIFETIME 960	/* 15 minutes + a bit */

#define DEFAULT_FLAPCOUNT 5
int flapcount = DEFAULT_FLAPCOUNT;
int flapthreshold = (DEFAULT_FLAPCOUNT+1)*5*60;	/* Seconds - if more than flapcount changes during this period, it's flapping */

htnames_t *metanames = NULL;
typedef struct xymond_meta_t {
	htnames_t *metaname;
	char *value;
	struct xymond_meta_t *next;
} xymond_meta_t;

typedef struct ackinfo_t {
	int level;
	time_t received, validuntil, cleartime;
	char *ackedby;
	char *msg;
	struct ackinfo_t *next;
} ackinfo_t;

typedef struct testinfo_t {
	char *name;
	int clientsave;
} testinfo_t;

typedef struct modifier_t {
	char *source, *cause;
	int color, valid;
	struct modifier_t *next;
} modifier_t;

/* This holds all information about a single status */
typedef struct xymond_log_t {
	struct xymond_hostlist_t *host;
	testinfo_t *test;
	char *origin;
	int color, oldcolor, activealert, histsynced, downtimeactive, flapping, oldflapcolor, currflapcolor;
	char *testflags;
	char *grouplist;        /* For extended status reports (e.g. from xymond_client) */
	char sender[IP_ADDR_STRLEN];
	char transport[24];	/* How the last report arrived: see set_transport() */
	time_t lastchange;	/* When the currently recorded color began: its hold-time */
	time_t *flapchange;	/* Table of the most recent status-change times, used for flap detection */
	time_t pregaplastchange;	/* The "lastchange" saved when a no-data gap began */
	time_t gapstart;	/* When that gap began; bounds how far a resume may bridge */
	int prevchangecolor;	/* The color held before the most recent change, or NO_COLOR before the first one */
	int pregapcolor;	/* The color recorded before the gap, or NO_COLOR when not in one */
	int gapreportedcolor;	/* The reporter's own color while a gap is open, or NO_COLOR */
	int lastreportedcolor;	/* The last real report's color, before any DOWNTIME rewrite */
	int pregapvalidity;	/* The report validity in force when the gap began, in minutes */
	int validity;		/* Minutes this test's reports stay valid; sizes the bridge bound */
	time_t logtime;		/* time when last update was received */
	time_t validtime;	/* time when status is no longer valid */
	time_t enabletime;	/* time when test auto-enables after a disable */
	time_t acktime;		/* time when test acknowledgement expires */
	time_t redstart, yellowstart;
	int maxackedcolor;	/* The most severe color that has been acked */
	unsigned char *message;
	int msgsz;
	unsigned char *dismsg, *ackmsg;
	char *cookie;
	time_t cookieexpires;
	struct xymond_meta_t *metas;
	struct modifier_t *modifiers;
	ackinfo_t *acklist;	/* Holds list of acks */
	unsigned long statuschangecount;
	struct xymond_log_t *next;
} xymond_log_t;

typedef struct clientmsg_list_t {
	char *collectorid;
	time_t timestamp;
	char *msg;
	char *sections;		/* Newline-delimited section names in "msg" - issue #201 */
	struct clientmsg_list_t *next;
} clientmsg_list_t;

/* This is a list of the hosts we have seen reports for, and links to their status logs */
typedef struct xymond_hostlist_t {
	char *hostname;
	char ip[IP_ADDR_STRLEN];
	enum { H_NORMAL, H_SUMMARY } hosttype;
	xymond_log_t *logs;
	xymond_log_t *pinglog; /* Points to entry in logs list, but we need it often */
	clientmsg_list_t *clientmsgs;
	time_t clientmsgtstamp;
	char clienttransport[24];	/* How the last client message arrived: see transport_text() */
	char clientsender[IP_ADDR_STRLEN];	/* And where from: both shown on the client column */
	time_t hostdatasaveexpires;
} xymond_hostlist_t;

typedef struct filecache_t {
	char *fn;
	long len;
	unsigned char *fdata;
} filecache_t;

typedef struct senderstats_t {
	char *senderip;
	unsigned long msgcount;
} senderstats_t;

void *rbhosts;				/* The hosts we have reports from */
void *rbtests;				/* The tests (columns) we have seen */
void *rborigins;			/* The origins we have seen */
void *rbcookies;			/* The cookies we use */
void *rbfilecache;
void *rbsenders;

sender_t *maintsenders = NULL;
sender_t *statussenders = NULL;
sender_t *adminsenders = NULL;
sender_t *wwwsenders = NULL;
sender_t *tracelist = NULL;
int      traceall = 0;
int      ignoretraced = 0;
int      clientsavemem = 1;	/* In memory */
int      clientsavedisk = 0;	/* On disk via the CLICHG channel */
int      allow_downloads = 1;
int	 defaultvalidity = 30;	/* Minutes */
int	 ackeachcolor = 0;
int	 defaultcookietime = 86400;	/* 1 day */

#define NOTALK 0
#define RECEIVING 1
#define RESPONDING 2

/* What a TLS connection waits for before it can go on (conn_t.sslwant) */
#define TLSWANT_READ 1
#define TLSWANT_WRITE 2

/* This struct describes an active connection with a Xymon client */
typedef struct conn_t {
	int sock;			/* Communications socket */
	struct sockaddr_storage addr;	/* Client source address, IPv4 or IPv6 */
	unsigned char *buf, *bufp;	/* Message buffer and pointer */
	size_t buflen, bufsz;		/* Active and maximum length of buffer */
	int doingwhat;			/* Communications state (NOTALK, READING, RESPONDING) */
	time_t timeout;			/* When the timeout for this connection happens, on gettimer()'s clock */
#ifdef HAVE_OPENSSL
	SSL *ssl;			/* The TLS session of a --tls-listen connection, else NULL */
	int sslwant;			/* TLSWANT_READ or _WRITE: what TLS waits for, else 0 */
#endif
	time_t firstbyte;		/* When it is dropped if it has sent nothing by then, on gettimer()'s clock */
	int heard;			/* Whether it has sent anything yet */
	int readpass;			/* Been through a read pass: only then does it count toward the pressure total (idle_from) */
	int pollidx;			/* Its slot in the poll() array this pass, -1 when it is not polled */
	struct conn_t *next;
} conn_t;

/*
 * A connection that has sent nothing is dropped after IDLE_FIRSTBYTE
 * seconds rather than --timeout; a message that is arriving keeps the whole
 * --timeout. And once IDLE_PRESSURE such connections are open, at most
 * IDLE_PER_SENDER more are taken from one sender -- an IPv4 address or an
 * IPv6 /64, as sockaddr_same_sender() compares them -- so that a single host
 * holding connections open cannot use up xymond's file descriptors and
 * leave every other client unanswered.
 *
 * The cap waits for that pressure because a working client can be silent
 * for a while too: a TLS client connects, then sets up its context, then
 * sends. Many such clients behind one address, reporting in the same
 * second, are a burst, not an attack, and below IDLE_PRESSURE nothing is
 * refused. IDLE_PRESSURE is a quarter of the 1024 connections xymond
 * was sized for; IDLE_PER_SENDER keeps the senders needed to fill the rest
 * at (1024 - IDLE_PRESSURE) / IDLE_PER_SENDER, about 48.
 *
 * How many connections may be open at once is MAXCONNECTIONS: from
 * XYMOND_MAXCONNECTIONS in xymonserver.cfg, else what the descriptor
 * limit leaves after a reserve for files and channels, and one descriptor
 * per listener. A connection past it is refused at accept(). The loop polls with poll(),
 * so no FD_SETSIZE bounds it: the limit is the process's, and the
 * administrator's.
 */
#define MAXCONNECTIONS_RESERVE 64	/* descriptors kept back for files and channels; listeners are reserved on top */
#define IDLE_FIRSTBYTE 5
#define IDLE_PRESSURE 256
#define IDLE_PER_SENDER 16

/*
 * Count the open connections that have sent nothing yet, two ways:
 *  - *all, the pressure total, counts only connections proven silent by a read
 *    pass (readpass): a batch of distinct new clients accepted together does
 *    not by itself look like pressure, so below the threshold a burst is taken
 *    whole.
 *  - the return value, the count from the sender of sa (sockaddr_same_sender),
 *    also counts this sender's connections accepted in the current pass and not
 *    yet read. Once pressure is reached, that stops one sender slipping a whole
 *    accept batch past its per-sender cap by arriving faster than a read pass
 *    can classify it -- which it otherwise could, now that a pass takes many
 *    connections at once rather than one.
 */
static int idle_from(conn_t *head, struct sockaddr *sa, int *all)
{
	conn_t *cw;
	int idle = 0;

	*all = 0;
	for (cw = head; (cw); cw = cw->next) {
		if ((cw->doingwhat != RECEIVING) || cw->heard) continue;
		if (cw->readpass) (*all)++;
		if (sockaddr_same_sender((struct sockaddr *)&cw->addr, sa)) idle++;
	}
	return idle;
}

enum droprencmd_t { CMD_DROPHOST, CMD_DROPTEST, CMD_RENAMEHOST, CMD_RENAMETEST, CMD_DROPSTATE };

static volatile int running = 1;
static volatile int reloadconfig = 0;
static volatile time_t nextcheckpoint = 0;
static volatile int dologswitch = 0;
static volatile int reloadtls = 0;
static volatile int gotalarm = 0;

/* Our channels to worker modules */
xymond_channel_t *statuschn = NULL;	/* Receives full "status" messages */
xymond_channel_t *stachgchn = NULL;	/* Receives brief message about a status change */
xymond_channel_t *pagechn   = NULL;	/* Receives alert messages (triggered from status changes) */
xymond_channel_t *datachn   = NULL;	/* Receives raw "data" messages */
xymond_channel_t *noteschn  = NULL;	/* Receives raw "notes" messages */
xymond_channel_t *enadischn = NULL;	/* Receives "enable" and "disable" messages */
xymond_channel_t *clientchn = NULL;	/* Receives "client" messages */
xymond_channel_t *clichgchn = NULL;	/* Receives "clichg" messages */
xymond_channel_t *userchn   = NULL;	/* Receives "usermsg" messages */

static int backfeedqueue = -1;
static unsigned long backfeedcount = 0;
static char *bf_buf = NULL;
static int bf_bufsz = 0;

#define NO_COLOR (COL_COUNT)
static char *colnames[COL_COUNT+1];
int alertcolors, okcolors;
enum alertstate_t { A_OK, A_ALERT, A_UNDECIDED };

typedef struct ghostlist_t {
	char *name;
	char *sender;
	time_t tstamp, matchtime;
} ghostlist_t;
void *rbghosts;

typedef struct multisrclist_t {
	char *id;
	char *senders[2];
	time_t tstamp;
} multisrclist_t;
void *rbmultisrc;

enum ghosthandling_t ghosthandling = GH_LOG;

char *checkpointfn = NULL;
FILE *dbgfd = NULL;
char *dbghost = NULL;
time_t boottimer = 0;
int  hostcount = 0;
char *ackinfologfn = NULL;
FILE *ackinfologfd = NULL;

char *defaultreddelay = NULL, *defaultyellowdelay = NULL;

typedef struct xymond_statistics_t {
	char *cmd;
	unsigned long count;
} xymond_statistics_t;

xymond_statistics_t xymond_stats[] = {
	{ "status", 0 },
	{ "combo", 0 },
	{ "extcombo", 0 },
	{ "page", 0 },
	{ "summary", 0 },
	{ "data", 0 },
	{ "clientlog", 0 },
	{ "hostdatasave", 0 },
	{ "client", 0 },
	{ "notes", 0 },
	{ "enable", 0 },
	{ "disable", 0 },
	{ "modify", 0 },
	{ "ack", 0 },
	{ "config", 0 },
	{ "query", 0 },
	{ "xymondboard", 0 },
	{ "xymondlog", 0 },
	{ "hostinfo", 0 },
	{ "drop", 0 },
	{ "rename", 0 },
	{ "dummy", 0 },
	{ "ping", 0 },
	{ "notify", 0 },
	{ "schedule", 0 },
	{ "download", 0 },
	{ NULL, 0 }
};

enum boardfield_t { F_NONE, F_IP, F_HOSTNAME, F_TESTNAME, F_MATCHEDTAG, F_COLOR,
		    F_PREVREPORTCOLOR, F_PREVCHANGECOLOR, F_PREVGAPCOLOR, F_FLAGS,
		    F_LASTCHANGE, F_LOGTIME, F_VALIDTIME, F_ACKTIME, F_DISABLETIME,
		    F_SENDER, F_TRANSPORT, F_COOKIE, F_LINE1,
		    F_ACKMSG, F_DISMSG, F_MSG, F_CLIENT, F_CLIENTTSTAMP,
		    F_ACKLIST,
		    F_HOSTINFO,
		    F_FLAPINFO,
		    F_STATS,
		    F_MODIFIERS,
		    F_LAST };

typedef struct boardfieldnames_t {
	char *name;
	enum boardfield_t id;
} boardfieldnames_t;

boardfieldnames_t boardfieldnames[] = {
	{ "ip", F_IP },
	{ "hostname", F_HOSTNAME },
	{ "matchedtag", F_MATCHEDTAG },
	{ "matchedtags", F_MATCHEDTAG },
	{ "testname", F_TESTNAME },
	{ "color", F_COLOR },
	/* The canonical names say when each one moves; the aliases are the names
	 * xymond uses internally and the ones the first consumer of these fields
	 * already queries (axians/xymon#10). Same precedent as matchedtag(s). */
	{ "prevreportcolor", F_PREVREPORTCOLOR },
	{ "oldcolor", F_PREVREPORTCOLOR },
	{ "prevchangecolor", F_PREVCHANGECOLOR },
	{ "previouscolor", F_PREVCHANGECOLOR },
	{ "prevgapcolor", F_PREVGAPCOLOR },
	{ "flags", F_FLAGS },
	{ "lastchange", F_LASTCHANGE },
	{ "logtime", F_LOGTIME },
	{ "validtime", F_VALIDTIME },
	{ "acktime", F_ACKTIME },
	{ "disabletime", F_DISABLETIME },
	{ "sender", F_SENDER },
	{ "transport", F_TRANSPORT },
	{ "cookie", F_COOKIE },
	{ "line1", F_LINE1 },
	{ "ackmsg", F_ACKMSG },
	{ "dismsg", F_DISMSG },
	{ "msg", F_MSG },
	{ "client", F_CLIENT },
	{ "clntstamp", F_CLIENTTSTAMP },
	{ "acklist", F_ACKLIST },
	{ "XMH_", F_HOSTINFO },
	{ "flapinfo", F_FLAPINFO },
	{ "stats", F_STATS },
	{ "modifiers", F_MODIFIERS },
	{ NULL, F_LAST },
};
typedef struct boardfields_t {
	enum boardfield_t field;
	enum xmh_item_t xmhfield; /* Only for field == F_HOSTINFO */
} boardfield_t;

enum filtertype_t { FILTER_XMH, FILTER_PAGEPATH, FILTER_TEST, FILTER_FIELD, FILTER_FIELDTIME, FILTER_TAG, FILTER_COLOR, FILTER_ACKLEVEL, FILTER_NOTDOWN, FILTER_DOWN };

/* Filtration comparison flags */
#define COMPARE_GT	(1 << 0)
#define COMPARE_GE	(1 << 1)
#define COMPARE_LT	(1 << 2)
#define COMPARE_LE	(1 << 3)
#define COMPARE_EQ	(1 << 4)
#define COMPARE_NE	(1 << 5)
#define COMPARE_INTVL	(1 << 29)

typedef struct hostfilter_rec_t {
	enum filtertype_t filtertype;
	pcre2_code *wantedptn; int wantedvalue;
	struct hostfilter_rec_t *next;
	enum xmh_item_t field;	/* Only for filtertype == FILTER_XMH */
	enum boardfield_t boardfield;	/* Only for filtertype == FILTER_FIELD(TIME) */
	unsigned int flags;	/* Private filter flags */
	xtreePos_t handle;
} hostfilter_rec_t;


/* Statistics counters */
unsigned long msgs_total = 0;
unsigned long msgs_total_last = 0;
time_t last_stats_time = 0;

/* List of scheduled (future) tasks */
typedef struct scheduletask_t {
	int id;
	time_t executiontime;
	char *command;
	char *sender;
	struct scheduletask_t *next;
} scheduletask_t;
scheduletask_t *schedulehead = NULL;
int nextschedid = 1;

void update_statistics(char *cmd)
{
	int i;

	dbgprintf("-> update_statistics\n");

	if (!cmd) {
		dbgprintf("No command for update_statistics\n");
		return;
	}

	msgs_total++;

	i = 0;
	while (xymond_stats[i].cmd && strncmp(xymond_stats[i].cmd, cmd, strlen(xymond_stats[i].cmd))) { i++; }
	xymond_stats[i].count++;

	dbgprintf("<- update_statistics\n");
}

char *generate_stats(void)
{
	static strbuffer_t *statsbuf = NULL;
	time_t now = getcurrenttime(NULL);
	time_t nowtimer = gettimer();
	int i, clients;
	char bootuptxt[40];
	char uptimetxt[40];
	xtreePos_t ghandle;
	time_t uptime = (nowtimer - boottimer);
	time_t boottstamp = (now - uptime);
	char msgline[2048];
	char versiontxt[256];
	char *buildid;

	dbgprintf("-> generate_stats\n");

	MEMDEFINE(bootuptxt);
	MEMDEFINE(uptimetxt);

	if (statsbuf == NULL) {
		statsbuf = newstrbuffer(8192);
	}
	else {
		clearstrbuffer(statsbuf);
	}

	strftime(bootuptxt, sizeof(bootuptxt), "%d-%b-%Y %T", localtime(&boottstamp));
	sprintf(uptimetxt, "%d days, %02d:%02d:%02d", 
		(int)(uptime / 86400), (int)(uptime % 86400)/3600, (int)(uptime % 3600)/60, (int)(uptime % 60));

	/*
	 * Name the build's commit beside the release number when there is one,
	 * as the web-page footer does with &XYMONBUILD. XYMONBUILD is empty for
	 * a release, and then the line is the plain number. This is display text
	 * on xymond's own status page, not a value any program compares.
	 */
	buildid = xgetenv("XYMONBUILD");
	if (buildid && *buildid)
		snprintf(versiontxt, sizeof(versiontxt), "%s %s", VERSION, buildid);
	else
		snprintf(versiontxt, sizeof(versiontxt), "%s", VERSION);

	sprintf(msgline, "status %s.xymond %s\nStatistics for Xymon daemon\nVersion: %s\nUp since %s (%s)\n\n",
		xgetenv("MACHINE"), colorname(errbuf ? COL_YELLOW : COL_GREEN), versiontxt, bootuptxt, uptimetxt);
	addtobuffer(statsbuf, msgline);
	sprintf(msgline, "Incoming messages      : %10ld\n", msgs_total);
	addtobuffer(statsbuf, msgline);
	i = 0;
	while (xymond_stats[i].cmd) {
		sprintf(msgline, "- %-20s : %10ld\n", xymond_stats[i].cmd, xymond_stats[i].count);
		addtobuffer(statsbuf, msgline);
		i++;
	}
	sprintf(msgline, "- %-20s : %10ld\n", "Bogus/Timeouts ", xymond_stats[i].count);
	addtobuffer(statsbuf, msgline);

	if ((now > last_stats_time) && (last_stats_time > 0)) {
		sprintf(msgline, "Incoming messages/sec  : %10ld (average last %d seconds)\n", 
			((msgs_total - msgs_total_last) / (now - last_stats_time)), 
			(int)(now - last_stats_time));
		addtobuffer(statsbuf, msgline);
	}
	msgs_total_last = msgs_total;

	addtobuffer(statsbuf, "\n");
	clients = semctl(statuschn->semid, CLIENTCOUNT, GETVAL);
	sprintf(msgline, "status channel messages: %10ld (%d readers)\n", statuschn->msgcount, clients);
	addtobuffer(statsbuf, msgline);
	clients = semctl(stachgchn->semid, CLIENTCOUNT, GETVAL);
	sprintf(msgline, "stachg channel messages: %10ld (%d readers)\n", stachgchn->msgcount, clients);
	addtobuffer(statsbuf, msgline);
	clients = semctl(pagechn->semid, CLIENTCOUNT, GETVAL);
	sprintf(msgline, "page   channel messages: %10ld (%d readers)\n", pagechn->msgcount, clients);
	addtobuffer(statsbuf, msgline);
	clients = semctl(datachn->semid, CLIENTCOUNT, GETVAL);
	sprintf(msgline, "data   channel messages: %10ld (%d readers)\n", datachn->msgcount, clients);
	addtobuffer(statsbuf, msgline);
	clients = semctl(noteschn->semid, CLIENTCOUNT, GETVAL);
	sprintf(msgline, "notes  channel messages: %10ld (%d readers)\n", noteschn->msgcount, clients);
	addtobuffer(statsbuf, msgline);
	clients = semctl(enadischn->semid, CLIENTCOUNT, GETVAL);
	sprintf(msgline, "enadis channel messages: %10ld (%d readers)\n", enadischn->msgcount, clients);
	addtobuffer(statsbuf, msgline);
	clients = semctl(clientchn->semid, CLIENTCOUNT, GETVAL);
	sprintf(msgline, "client channel messages: %10ld (%d readers)\n", clientchn->msgcount, clients);
	addtobuffer(statsbuf, msgline);
	clients = semctl(clichgchn->semid, CLIENTCOUNT, GETVAL);
	sprintf(msgline, "clichg channel messages: %10ld (%d readers)\n", clichgchn->msgcount, clients);
	addtobuffer(statsbuf, msgline);
	clients = semctl(userchn->semid, CLIENTCOUNT, GETVAL);
	sprintf(msgline, "user   channel messages: %10ld (%d readers)\n", userchn->msgcount, clients);
	addtobuffer(statsbuf, msgline);
	sprintf(msgline, "backfeed messages      : %10ld\n", backfeedcount);
	addtobuffer(statsbuf, msgline);

	ghandle = xtreeFirst(rbghosts);
	if (ghandle != xtreeEnd(rbghosts)) addtobuffer(statsbuf, "\n\nGhost reports:\n");
	for (; (ghandle != xtreeEnd(rbghosts)); ghandle = xtreeNext(rbghosts, ghandle)) {
		ghostlist_t *gwalk = (ghostlist_t *)xtreeData(rbghosts, ghandle);

		/* Skip records older than 10 minutes */
		if (gwalk->tstamp < (nowtimer - 600)) continue;
		sprintf(msgline, "  %-15s reported host %s\n", gwalk->sender, htmlquoted(gwalk->name));
		addtobuffer(statsbuf, msgline);
	}

	ghandle = xtreeFirst(rbmultisrc);
	if (ghandle != xtreeEnd(rbmultisrc)) addtobuffer(statsbuf, "\n\nMulti-source statuses\n");
	for (; (ghandle != xtreeEnd(rbmultisrc)); ghandle = xtreeNext(rbmultisrc, ghandle)) {
		multisrclist_t *mwalk = (multisrclist_t *)xtreeData(rbmultisrc, ghandle);

		/* Skip records older than 10 minutes */
		if (mwalk->tstamp < (nowtimer - 600)) continue;
		sprintf(msgline, "  %-25s reported by %s and %s\n", mwalk->id, mwalk->senders[0], mwalk->senders[1]);
		addtobuffer(statsbuf, msgline);
	}

	if (errbuf) {
		addtobuffer(statsbuf, "\n\nLatest error messages:\n");
		addtobuffer(statsbuf, prehtmlquoted(errbuf));
		addtobuffer(statsbuf, "\n");
	}

	MEMUNDEFINE(bootuptxt);
	MEMUNDEFINE(uptimetxt);

	dbgprintf("<- generate_stats\n");

	return STRBUF(statsbuf);
}


char *totalclientmsg(clientmsg_list_t *msglist)
{
	static strbuffer_t *result = NULL;
	clientmsg_list_t *mwalk;
	time_t nowtimer = gettimer();

	if (!result) result = newstrbuffer(10240);

	clearstrbuffer(result);
	for (mwalk = msglist; (mwalk); mwalk = mwalk->next) {
		if ((mwalk->timestamp + MAX_SUBCLIENT_LIFETIME) < nowtimer) continue; /* Expired data */
		addtobuffer_many(result, "\n[collector:", mwalk->collectorid, "]\n", mwalk->msg, NULL);
	}

	return STRBUF(result);
}

enum alertstate_t decide_alertstate(int color)
{
	if ((okcolors & (1 << color)) != 0) return A_OK;
	else if ((alertcolors & (1 << color)) != 0) return A_ALERT;
	else return A_UNDECIDED;
}


char *check_downtime(char *hostname, char *testname)
{
	void *hinfo = hostinfo(hostname);
	char *dtag;
	char *holkey;

	if (hinfo == NULL) return NULL;

	dtag = xmh_item(hinfo, XMH_DOWNTIME);
	holkey = xmh_item(hinfo, XMH_HOLIDAYS);
	if (dtag && *dtag) {
		static char *downtag = NULL;
		static unsigned char *cause = NULL;
		static int causelen = 0;
		char *s1, *s2, *s3, *s4, *s5, *p;
		char timetxt[30];

		if (downtag) xfree(downtag);
		if (cause) xfree(cause);

		p = downtag = strdup(dtag);
		do {
			/* Its either DAYS:START:END or SERVICE:DAYS:START:END:CAUSE */

			s1 = p; p += strcspn(p, ":"); if (*p != '\0') { *p = '\0'; p++; }
			s2 = p; p += strcspn(p, ":"); if (*p != '\0') { *p = '\0'; p++; }
			s3 = p; p += strcspn(p, ":;,"); 
			if ((*p == ',') || (*p == ';') || (*p == '\0')) { 
				if (*p != '\0') { *p = '\0'; p++; }
				snprintf(timetxt, sizeof(timetxt), "%s:%s:%s", s1, s2, s3);
				cause = strdup("Planned downtime");
				s1 = "*";
			}
			else if (*p == ':') {
				*p = '\0'; p++; 
				s4 = p; p += strcspn(p, ":"); if (*p != '\0') { *p = '\0'; p++; }
				s5 = p; p += strcspn(p, ",;"); if (*p != '\0') { *p = '\0'; p++; }
				snprintf(timetxt, sizeof(timetxt), "%s:%s:%s", s2, s3, s4);
				getescapestring(s5, &cause, &causelen);
			}

			if (within_sla(holkey, timetxt, 0)) {
				char *onesvc, *buf;

				if (strcmp(s1, "*") == 0) return cause;

				onesvc = strtok_r(s1, ",", &buf);
				while (onesvc) {
					/* A named service matches only a message that carries a
					   test name; one without a test (host.<empty>) matches no
					   specific service, though a later "*" line still can. */
					if (testname && (strcmp(onesvc, testname) == 0)) return cause;
					onesvc = strtok_r(NULL, ",", &buf);
				}
			}

			/* This definition's "cause" was not returned, so free it before the
			   next definition replaces the pointer. strdup() above and
			   getescapestring() (which malloc()s a fresh buffer without freeing
			   the old one) both overwrite it, so an inactive window -- when
			   within_sla() is false and the old free was skipped -- leaked it. */
			if (cause) xfree(cause);
		} while (*p);
	}

	return NULL;
}

xymond_hostlist_t *create_hostlist_t(char *hostname, char *ip)
{
	xymond_hostlist_t *hitem;

	hitem = (xymond_hostlist_t *) calloc(1, sizeof(xymond_hostlist_t));
	hitem->hostname = strdup(hostname);
	strcpy(hitem->ip, ip);
	if (strcmp(hostname, "summary") == 0) hitem->hosttype = H_SUMMARY;
	else hitem->hosttype = H_NORMAL;
	xtreeAdd(rbhosts, hitem->hostname, hitem);

	return hitem;
}

testinfo_t *create_testinfo(char *name)
{
	testinfo_t *newrec;

	newrec = (testinfo_t *)calloc(1, sizeof(testinfo_t));
	newrec->name = strdup(name);
	newrec->clientsave = clientsavedisk;
	xtreeAdd(rbtests, newrec->name, newrec);

	return newrec;
}

void posttochannel(xymond_channel_t *channel, char *channelmarker, 
		   char *msg, char *sender, char *hostname, xymond_log_t *log, char *readymsg)
{
	struct sembuf s;
	int clients;
	int n;
	struct timeval tstamp;
	struct timezone tz;
	int semerr = 0;
	unsigned int bufsz = 1024*shbufsz(channel->channelid);
	void *hi;
	char *pagepath, *classname, *osname;
	time_t timeroffset = (getcurrenttime(NULL) - gettimer());

	dbgprintf("-> posttochannel\n");

	/* First see how many users are on this channel */
	clients = semctl(channel->semid, CLIENTCOUNT, GETVAL);
	if (clients == 0) {
		dbgprintf("Dropping message - no readers\n");
		return;
	}

	/* 
	 * Wait for BOARDBUSY to go low.
	 * We need a loop here, because if we catch a signal
	 * while waiting on the semaphore, then we need to
	 * re-start the semaphore wait. Otherwise we may
	 * end up with semaphores that are out of sync
	 * (GOCLIENT goes up while a worker waits for it 
	 *  to go to 0).
	 */
	gotalarm = 0; alarm(5);
	do {
		s.sem_num = BOARDBUSY; s.sem_op = 0; s.sem_flg = 0;
		n = semop(channel->semid, &s, 1);
		if (n == -1) {
			semerr = errno;
			if (semerr != EINTR) errprintf("semop failed, %s\n", strerror(errno));
		}
	} while ((n == -1) && (semerr == EINTR) && running && !gotalarm);
	alarm(0);
	if (!running) return;

	/* Check if the alarm fired */
	if (gotalarm) {
		errprintf("BOARDBUSY locked at %d, GETNCNT is %d, GETPID is %d, %d clients\n",
			  semctl(channel->semid, BOARDBUSY, GETVAL),
			  semctl(channel->semid, BOARDBUSY, GETNCNT),
			  semctl(channel->semid, BOARDBUSY, GETPID),
			  semctl(channel->semid, CLIENTCOUNT, GETVAL));
		return;
	}

	/* Check if we failed to grab the semaphore */
	if (n == -1) {
		errprintf("Dropping message due to semaphore error\n");
		return;
	}

	/* All clear, post the message */
	if (channel->seq == 999999) channel->seq = 0;
	channel->seq++;
	channel->msgcount++;
	gettimeofday(&tstamp, &tz);
	if (readymsg) {
		n = snprintf(channel->channelbuf, (bufsz-5),
			    "@@%s#%u/%s|%d.%06d|%s|%s", 
			    channelmarker, channel->seq, 
			    (hostname ? hostname : "*"), 
			    (int) tstamp.tv_sec, (int) tstamp.tv_usec,
			    sender, readymsg);
		if (n > (bufsz-5)) {
			char *p, *overmsg = readymsg;
			*(overmsg+100) = '\0';
			p = strchr(overmsg, '\n'); if (p) *p = '\0';
			errprintf("Oversize data/client msg from %s truncated (n=%d, limit %d)\nFirst line: %s\n", 
				   sender, n, bufsz, overmsg);
		}
		*(channel->channelbuf + bufsz - 5) = '\0';
	}
	else {
		switch(channel->channelid) {
		  case C_STATUS:
			hi = hostinfo(hostname);
			pagepath = (hi ? xmh_item(hi, XMH_ALLPAGEPATHS) : "");
			classname = (hi ? xmh_item(hi, XMH_CLASS) : "");
			if (!classname) classname = "";

			n = snprintf(channel->channelbuf, (bufsz-5),
				"@@%s#%u/%s|%d.%06d|%s|%s|%s|%s|%d|%s|%s|%s|%d", 
				channelmarker, channel->seq, hostname, 		/*  0 */
				(int) tstamp.tv_sec, (int) tstamp.tv_usec,	/*  1 */
				sender, 					/*  2 */
				log->origin, 					/*  3 */
				hostname, 					/*  4 */
				log->test->name, 				/*  5 */
				(int) log->validtime, 				/*  6 */
				colnames[log->color], 				/*  7 */
				(log->testflags ? log->testflags : ""),		/*  8 */
				colnames[log->oldcolor], 			/*  9 */
				(int) log->lastchange); 			/* 10 */
			if (n < (bufsz-5)) {
				n += snprintf(channel->channelbuf+n, (bufsz-n-5), "|%d|%s",	/* 11+12 */
					(int)log->acktime, nlencode(log->ackmsg));
			}
			if (n < (bufsz-5)) {
				n += snprintf(channel->channelbuf+n, (bufsz-n-5), "|%d|%s",	/* 13+14 */
					(int)log->enabletime, nlencode(log->dismsg));
			}
			if (n < (bufsz-5)) {
				n += snprintf(channel->channelbuf+n, (bufsz-n-5), "|%d",	/* 15 */
					(int)(log->host->clientmsgtstamp + timeroffset));
			}
			if (n < (bufsz-5)) {
				n += snprintf(channel->channelbuf+n, (bufsz-n-5), "|%s", classname);	/* 16 */
			}
			if (n < (bufsz-5)) {
				n += snprintf(channel->channelbuf+n, (bufsz-n-5), "|%s", pagepath);	/* 17 */
			}
			if (n < (bufsz-5)) {
				n += snprintf(channel->channelbuf+n, (bufsz-n-5), "|%d",	/* 18 */
					(int)log->flapping);
			}
			if (n < (bufsz-5)) {
				modifier_t *mwalk;

				n += snprintf(channel->channelbuf+n, (bufsz-n-5), "|");
				mwalk = log->modifiers;						/* 19 */
				while ((n < (bufsz-5)) && mwalk) {
					if (mwalk->valid > 0) {
						n += snprintf(channel->channelbuf+n, (bufsz-n-5), "%s",
								nlencode(mwalk->cause));
					}
					mwalk = mwalk->next;
				}
			}
			if (n < (bufsz-5)) {
				n += snprintf(channel->channelbuf+n, (bufsz-n-5), "\n%s", msg);
			}
			if (n > (bufsz-5)) {
				errprintf("Oversize status msg from %s for %s:%s truncated (n=%d, limit=%d)\n", 
					sender, hostname, log->test->name, n, bufsz);
			}
			*(channel->channelbuf + bufsz - 5) = '\0';
			break;

		  case C_STACHG:
			n = snprintf(channel->channelbuf, (bufsz-5),
				"@@%s#%u/%s|%d.%06d|%s|%s|%s|%s|%d|%s|%s|%d", 
				channelmarker, channel->seq, hostname, 		/*  0 */
				(int) tstamp.tv_sec, (int) tstamp.tv_usec,	/*  1 */
				sender,						/*  2 */ 
				log->origin,					/*  3 */ 
				hostname,					/*  4 */ 
				log->test->name,				/*  5 */ 
				(int) log->validtime,				/*  6 */ 
				colnames[log->color],				/*  7 */ 
				colnames[log->oldcolor],			/*  8 */ 
				(int) log->lastchange)			/*  9 */;
			if (n < (bufsz-5)) {
				n += snprintf(channel->channelbuf+n, (bufsz-n-5), "|%d|%s",	/* 10+11 */
					(int)log->enabletime, nlencode(log->dismsg));
			}
			if (n < (bufsz-5)) {
				n += snprintf(channel->channelbuf+n, (bufsz-n-5), "|%d", 	/* 12 */
						log->downtimeactive);
			}
			if (n < (bufsz-5)) {
				n += snprintf(channel->channelbuf+n, (bufsz-n-5), "|%d", 	/* 13 */
						(int) (log->host->clientmsgtstamp + timeroffset));
			}
			if (n < (bufsz-5)) {
				modifier_t *mwalk;

				n += snprintf(channel->channelbuf+n, (bufsz-n-5), "|");
				mwalk = log->modifiers;						/* 14 */
				while ((n < (bufsz-5)) && mwalk) {
					if (mwalk->valid > 0) {
						n += snprintf(channel->channelbuf+n, (bufsz-n-5), "%s",
								nlencode(mwalk->cause));
					}
					mwalk = mwalk->next;
				}
			}
			if (n < (bufsz-5)) {
				n += snprintf(channel->channelbuf+n, (bufsz-n-5), "\n%s", msg);
			}
			if (n > (bufsz-5)) {
				errprintf("Oversize stachg msg from %s for %s:%s truncated (n=%d, limit=%d)\n", 
					sender, hostname, log->test->name, n, bufsz);
			}
			*(channel->channelbuf + bufsz - 5) = '\0';
			break;

		  case C_CLICHG:
			n = snprintf(channel->channelbuf, (bufsz-5),
				"@@%s#%u/%s|%d.%06d|%s|%s|%d\n%s",
				channelmarker, channel->seq, hostname, (int) tstamp.tv_sec, (int) tstamp.tv_usec,
				sender, hostname, (int) (log->host->clientmsgtstamp + timeroffset), 
				totalclientmsg(log->host->clientmsgs));
			if (n > (bufsz-5)) {
				errprintf("Oversize clichg msg from %s for %s truncated (n=%d, limit=%d)\n", 
					sender, hostname, n, bufsz);
			}
			*(channel->channelbuf + bufsz - 5) = '\0';
			break;

		  case C_PAGE:
			if (strcmp(channelmarker, "ack") == 0) {
				n = snprintf(channel->channelbuf, (bufsz-5),
					"@@%s#%u/%s|%d.%06d|%s|%s|%s|%s|%d\n%s", 
					channelmarker, channel->seq, hostname, (int) tstamp.tv_sec, (int) tstamp.tv_usec,
					sender, hostname, 
					log->test->name, log->host->ip,
					(int) log->acktime, msg);
			}
			else {
				hi = hostinfo(hostname);
				pagepath = (hi ? xmh_item(hi, XMH_ALLPAGEPATHS) : "");
				classname = (hi ? xmh_item(hi, XMH_CLASS) : "");
				osname = (hi ? xmh_item(hi, XMH_OS) : "");
				if (!classname) classname = "";
				if (!osname) osname = "";

				n = snprintf(channel->channelbuf, (bufsz-5),
					"@@%s#%u/%s|%d.%06d|%s|%s|%s|%s|%d|%s|%s|%d|%s|%s|%s|%s|%s", 
					channelmarker, channel->seq, hostname, (int) tstamp.tv_sec, (int) tstamp.tv_usec,
					sender, hostname, 
					log->test->name, log->host->ip, (int) log->validtime, 
					colnames[log->color], colnames[log->oldcolor], (int) log->lastchange,
					pagepath, 
					(log->cookie ? log->cookie : ""), 
					osname, classname, 
					(log->grouplist ? log->grouplist : ""));

				if (n < (bufsz-5)) {
					modifier_t *mwalk;

					n += snprintf(channel->channelbuf+n, (bufsz-n-5), "|");
					mwalk = log->modifiers;
					while ((n < (bufsz-5)) && mwalk) {
						if (mwalk->valid > 0) {
							n += snprintf(channel->channelbuf+n, (bufsz-n-5), "%s",
									nlencode(mwalk->cause));
						}
						mwalk = mwalk->next;
					}
				}

				if (n < (bufsz-5)) {
					n += snprintf(channel->channelbuf+n, (bufsz-n-5), "\n%s", msg);
				}
			}
			if (n > (bufsz-5)) {
				errprintf("Oversize page/ack/notify msg from %s for %s:%s truncated (n=%d, limit=%d)\n", 
					sender, hostname, (log->test->name ? log->test->name : "<none>"), n, bufsz);
			}
			*(channel->channelbuf + bufsz - 5) = '\0';
			break;

		  case C_DATA:
		  case C_CLIENT:
			/* Data channel messages are pre-formatted so we never go here */
			break;

		  case C_NOTES:
		  case C_USER:
			n = snprintf(channel->channelbuf,  (bufsz-5),
				"@@%s#%u/%s|%d.%06d|%s|%s\n%s", 
				channelmarker, channel->seq, hostname, (int) tstamp.tv_sec, (int) tstamp.tv_usec,
				sender, hostname, msg);
			if (n > (bufsz-5)) {
				errprintf("Oversize %s msg from %s for %s truncated (n=%d, limit=%d)\n", 
					((channel->channelid == C_NOTES) ? "notes" : "user"), 
					sender, hostname, n, bufsz);
			}
			*(channel->channelbuf + bufsz - 5) = '\0';
			break;

		  case C_ENADIS:
			{
				char *dism = "";

				if (log->dismsg) dism = nlencode(log->dismsg);
				n = snprintf(channel->channelbuf, (bufsz-5),
						"@@%s#%u/%s|%d.%06d|%s|%s|%s|%d|%s",
						channelmarker, channel->seq, hostname, (int) tstamp.tv_sec, (int)tstamp.tv_usec,
						sender, hostname, log->test->name, (int) log->enabletime, dism);
				if (n > (bufsz-5)) {
					errprintf("Oversize enadis msg from %s for %s:%s truncated (n=%d, limit=%d)\n", 
							sender, hostname, log->test->name, n, bufsz);
				}
			}
			*(channel->channelbuf + bufsz - 5) = '\0';
			break;

		  case C_FEEDBACK_QUEUE:
		  case C_LAST:
			break;
		}
	}
	/*
	 * To the workers, a line that starts with "@@" frames a record -- it
	 * ends one or starts the next -- and only xymond's own first line and
	 * the terminator below may do that. What follows the first line was
	 * copied in from outside (a status text, client data, a page or a
	 * note); a line of it starting with "@@" now starts with "@ " instead,
	 * the same length, so the bounds above still hold and only xymond's
	 * own framing lines begin with "@@".
	 */
	{
		char *p = strchr(channel->channelbuf, '\n');

		while (p && ((p = strstr(p, "\n@@")) != NULL)) {
			*(p+2) = ' ';
			p += 3;
		}
	}

	/* Terminate the message */
	strncat(channel->channelbuf, "\n@@\n", (bufsz-1));

	/* Let the readers know it is there.  */
	clients = semctl(channel->semid, CLIENTCOUNT, GETVAL); /* Get it again, maybe changed since last check */
	dbgprintf("Posting message %u to %d readers\n", channel->seq, clients);
	/* Up BOARDBUSY */
	s.sem_num = BOARDBUSY; 
	s.sem_op = (clients - semctl(channel->semid, BOARDBUSY, GETVAL)); 
	if (s.sem_op <= 0) {
		errprintf("How did this happen? clients=%d, s.sem_op=%d\n", clients, s.sem_op);
		s.sem_op = clients;
	}
	s.sem_flg = 0;
	n = semop(channel->semid, &s, 1);

	/* Make sure GOCLIENT is 0 */
	n = semctl(channel->semid, GOCLIENT, GETVAL);
	if (n > 0) {
		errprintf("Oops ... GOCLIENT is high (%d)\n", n);
	}

	s.sem_num = GOCLIENT; s.sem_op = clients; s.sem_flg = 0; 		/* Up GOCLIENT */
	n = semop(channel->semid, &s, 1);

	dbgprintf("<- posttochannel\n");

	return;
}

void post_clientdata_to_clichg(char *sender, xymond_hostlist_t *host)
{
	char *clientdata, *readymsg;
	int readylen;
	time_t timeroffset = (getcurrenttime(NULL) - gettimer());

	clientdata = totalclientmsg(host->clientmsgs);
	readylen = strlen(host->hostname) + strlen(clientdata) + 64;
	readymsg = (char *)malloc(readylen);
	snprintf(readymsg, readylen, "%s|%d|forced\n%s", host->hostname,
		(int)(host->clientmsgtstamp + timeroffset), clientdata);
	posttochannel(clichgchn, channelnames[C_CLICHG], NULL, sender, host->hostname, NULL, readymsg);
	xfree(readymsg);
}

void posttoall(char *msg)
{
	posttochannel(statuschn, msg, NULL, "xymond", NULL, NULL, "");
	posttochannel(stachgchn, msg, NULL, "xymond", NULL, NULL, "");
	posttochannel(pagechn, msg, NULL, "xymond", NULL, NULL, "");
	posttochannel(datachn, msg, NULL, "xymond", NULL, NULL, "");
	posttochannel(noteschn, msg, NULL, "xymond", NULL, NULL, "");
	posttochannel(enadischn, msg, NULL, "xymond", NULL, NULL, "");
	posttochannel(clientchn, msg, NULL, "xymond", NULL, NULL, "");
	posttochannel(clichgchn, msg, NULL, "xymond", NULL, NULL, "");
	posttochannel(userchn, msg, NULL, "xymond", NULL, NULL, "");
}


/*
 * True if a hostname uses only web-servable characters (XYMON_HOSTNAME_CHARS,
 * shared with the CGIs). A configured host whose canonical name fails this
 * still loads and is monitored, but its svcstatus/history/reportlog pages are
 * unreachable; warn_unreachable_hostnames() reports that once per config load.
 * Single scan, one definition for both the ghost-name guard and that warning.
 * (issue #309)
 */
static int hostname_web_safe(const char *name)
{
	return name[strspn(name, XYMON_HOSTNAME_CHARS)] == '\0';
}

/*
 * Warn about configured hosts whose canonical name the web interface cannot
 * serve. Called once after each hosts.cfg (re)load in the daemon, NOT from the
 * shared loader -- that runs in every short-lived CGI process and would repeat
 * the warning on every page render.
 */
static void warn_unreachable_hostnames(void)
{
	void *hrec;

	for (hrec = first_host(); hrec; hrec = next_host(hrec, 0)) {
		char *name = xmh_item(hrec, XMH_HOSTNAME);

		if (!name) continue;

		/* A literal comma is not monitored at all, although
		 * XYMON_HOSTNAME_CHARS lists it (the CGIs need it for the 192,168,1,1
		 * IP spelling): get_hts() runs the hostname of every status message
		 * through uncommafy(), so the results for a configured "foo,bar" arrive
		 * as "foo.bar" and never match this entry. Say so, rather than the
		 * "it is monitored" of the message below. */
		if (strchr(name, ',')) {
			char *arrives = strdup(name);

			uncommafy(arrives);
			errprintf("Warning: hostname '%s' in hosts.cfg contains a comma; xymond turns it into a period on every status message, so its results arrive as '%s' and the host is not monitored. Remove the comma from the canonical name.\n", name, arrives);
			xfree(arrives);
		}
		else if (!hostname_web_safe(name))
			errprintf("Warning: hostname '%s' in hosts.cfg has characters the web interface cannot serve; it is monitored but its web pages are not reachable. Use an ASCII canonical name and a NAME: tag for the displayed spelling.\n", name);
	}
}

char *log_ghost(char *hostname, char *sender, char *msg)
{
	xtreePos_t ghandle;
	ghostlist_t *gwalk;
	char *result = NULL;
	time_t nowtimer = gettimer();

	dbgprintf("-> log_ghost\n");

	/* If debugging, log the full request */
	if (dbgfd) {
		fprintf(dbgfd, "\n---- combo message from %s ----\n%s---- end message ----\n", sender, msg);
		fflush(dbgfd);
	}

	if ((hostname == NULL) || (sender == NULL)) return NULL;

	ghandle = xtreeFind(rbghosts, hostname);
	gwalk = (ghandle != xtreeEnd(rbghosts)) ? (ghostlist_t *)xtreeData(rbghosts, ghandle) : NULL;

	/* Disallow weird test names - Note: a future version may restrict these to valid hostname + DNS labels and not preserve case */
	if (!gwalk && !hostname_web_safe(hostname) ) {
		errprintf("Bogus message from %s: Invalid new hostname '%s'\n", sender, hostname);
		return NULL;
	}

	if ((gwalk == NULL) || ((gwalk->matchtime + 600) < nowtimer)) {
		int found = 0;

		if (ghosthandling == GH_MATCH) {
			/* See if we can find this host just by ignoring domains */
			char *hostnodom, *p;
			void *hrec;

			hostnodom = strdup(hostname);
			p = strchr(hostnodom, '.'); if (p) *p = '\0';
			for (hrec = first_host(); (hrec && !found); hrec = next_host(hrec, 0)) {
				char *candname;
			
				candname = xmh_item(hrec, XMH_HOSTNAME);
				p = strchr(candname, '.'); if (p) *p = '\0';
				found = (strcasecmp(hostnodom, candname) == 0);
				if (p) *p = '.';
	
				if (found) {
					result = candname;
					xmh_set_item(hrec, XMH_CLIENTALIAS, hostname);
					errprintf("Matched ghost '%s' to host '%s'\n", hostname, result);
				}
			}
		}

		if (!found) {
			if (gwalk == NULL) {
				gwalk = (ghostlist_t *)calloc(1, sizeof(ghostlist_t));
				gwalk->name = strdup(hostname);
				gwalk->sender = strdup(sender);
				gwalk->tstamp = gwalk->matchtime = nowtimer;
				xtreeAdd(rbghosts, gwalk->name, gwalk);
			}
			else {
				if (gwalk->sender) xfree(gwalk->sender);
				gwalk->sender = strdup(sender);
				gwalk->tstamp = gwalk->matchtime = nowtimer;
			}
		}
	}
	else {
		if (gwalk->sender) xfree(gwalk->sender);
		gwalk->sender = strdup(sender);
		gwalk->tstamp = nowtimer;
	}

	dbgprintf("<- log_ghost\n");

	return result;
}

void log_multisrc(xymond_log_t *log, char *newsender)
{
	xtreePos_t ghandle;
	multisrclist_t *gwalk;
	char id[1024];

	dbgprintf("-> log_multisrc\n");

	snprintf(id, sizeof(id), "%s:%s", log->host->hostname, log->test->name);
	ghandle = xtreeFind(rbmultisrc, id);
	if (ghandle == xtreeEnd(rbmultisrc)) {
		gwalk = (multisrclist_t *)calloc(1, sizeof(multisrclist_t));
		gwalk->id = strdup(id);
		gwalk->senders[0] = strdup(log->sender);
		gwalk->senders[1] = strdup(newsender);
		gwalk->tstamp = gettimer();
		xtreeAdd(rbmultisrc, gwalk->id, gwalk);
	}
	else {
		gwalk = (multisrclist_t *)xtreeData(rbmultisrc, ghandle);
		xfree(gwalk->senders[0]); gwalk->senders[0] = strdup(log->sender);
		xfree(gwalk->senders[1]); gwalk->senders[1] = strdup(newsender);
		gwalk->tstamp = gettimer();
	}

	dbgprintf("<- log_multisrc\n");
}

xymond_log_t *find_log(hostfilter_rec_t *filter, xymond_hostlist_t **host)
{
	hostfilter_rec_t *fwalk;
	xymond_hostlist_t *hrec = NULL;
	testinfo_t *trec = NULL;
	xymond_log_t *lwalk;

	*host = NULL;
	if (!filter) return NULL;

	for (fwalk = filter; (fwalk); fwalk = fwalk->next) {
		switch(fwalk->filtertype) {
		  case FILTER_XMH:
			if ((fwalk->field == XMH_HOSTNAME) && (fwalk->handle != xtreeEnd(rbhosts))) *host = hrec = xtreeData(rbhosts, fwalk->handle);
			break;

		  case FILTER_TEST:
			if (fwalk->handle != xtreeEnd(rbtests)) trec = xtreeData(rbtests, fwalk->handle);
			break;

		  default:
			break;
		}
	}

	if (!hrec || !trec) return NULL;

	for (lwalk = hrec->logs; (lwalk && (lwalk->test != trec)); lwalk = lwalk->next);
	return lwalk;
}

int accept_test(void *hrec, char *testname)
{
	char *accept = xmh_item(hrec, XMH_ACCEPT_ONLY);
	char *p, *endp;

	if (!accept || !testname || !(*testname)) return 1;

	p = strstr(accept, testname);
	if (p) {
	    int testlength = strlen(testname);

	    while (p) {
		/*
		 * p points to where the testname is in the accept string. Must check that it
		 * points to a full word.
		 *
		 * Check :
		 * - if p points at (beginning of accept string, or there is a ',' right before p) AND
		 * - (p+strlen(testname) hits end of accept string, or it hits a ',')
		 */
		endp = p + testlength;
		if (((*endp == '\0') || (*endp == ',')) && ((p == accept) || (*(p-1) == ','))) return 1;
		/* no match, keep looking */
		p = strstr(endp, testname);
	    }
	}

	return 0;
}


/*
 * get_hts(), also giving the host's hosts.cfg address in knownip (size
 * IP_ADDR_STRLEN; empty when the host is not known), and its hosts.cfg name
 * in knownname. They are there even when no host record exists yet and none
 * is created, which is what a sender check needs: a host may report on
 * itself before its first status has made it a record.
 */
static void get_hts_ip(char *msg, char *sender, char *origin,
	     xymond_hostlist_t **host, testinfo_t **test, char **grouplist, xymond_log_t **log,
	     int *color, char **downcause, int *alltests, int createhost, int createlog, char *knownip, char **knownname);

void get_hts(char *msg, char *sender, char *origin,
	     xymond_hostlist_t **host, testinfo_t **test, char **grouplist, xymond_log_t **log,
	     int *color, char **downcause, int *alltests, int createhost, int createlog)
{
	get_hts_ip(msg, sender, origin, host, test, grouplist, log, color, downcause, alltests, createhost, createlog, NULL, NULL);
}

static void get_hts_ip(char *msg, char *sender, char *origin,
	     xymond_hostlist_t **host, testinfo_t **test, char **grouplist, xymond_log_t **log,
	     int *color, char **downcause, int *alltests, int createhost, int createlog, char *knownip, char **knownname)
{
	/*
	 * This routine takes care of finding existing status log records, or
	 * (if they don't exist) creating new ones for an incoming status.
	 *
	 * "msg" contains an incoming message. First list is of the form "KEYWORD host,domain.test COLOR"
	 */

	char *firstline, *p;
	char *hosttest, *hostname, *testname, *colstr, *grp;
	char hostip[IP_ADDR_STRLEN];
	xtreePos_t hosthandle, testhandle, originhandle;
	xymond_hostlist_t *hwalk = NULL;
	testinfo_t *twalk = NULL;
	int is_summary = 0;
	char *owalk = NULL;
	xymond_log_t *lwalk = NULL;

	dbgprintf("-> get_hts\n");

	MEMDEFINE(hostip);
	*hostip = '\0';

	*host = NULL;
	*test = NULL;
	*log = NULL;
	*color = -1;
	if (grouplist) *grouplist = NULL;
	if (knownname) *knownname = NULL;
	if (downcause) *downcause = NULL;
	if (alltests) *alltests = 0;

	hosttest = hostname = testname = colstr = grp = NULL;
	p = strchr(msg, '\n');
	if (p == NULL) {
		firstline = strdup(msg);
	}
	else {
		*p = '\0';
		firstline = strdup(msg); 
		*p = '\n';
	}

	p = strtok(firstline, " \t"); /* Keyword ... */
	if (p) {
		/* There might be a group-list */
		grp = strstr(p, "/group:");
		if (grp) grp += 7;
	}
	if (p) hosttest = strtok(NULL, " \t"); /* ... HOST.TEST combo ... */
	if (hosttest == NULL) goto done;
	colstr = strtok(NULL, " \t"); /* ... and the color (if any) */
	if (colstr) {
		*color = parse_color(colstr);
		/* Don't create log-entries if we get a bad color spec. */
		if (*color == -1) createlog = 0;
	}
	else createlog = 0;

	if (strncmp(msg, "summary", 7) == 0) {
		/* Summary messages are handled specially */
		hostname = hosttest;	/* This will always be "summary" */
		testname = strchr(hosttest, '.');
		if (testname) { *testname = '\0'; testname++; }
		is_summary = 1;
	}
	else {
		char *knownhostname;

		hostname = hosttest;
		testname = strrchr(hosttest, '.');
		if (testname) { *testname = '\0'; testname++; }
		uncommafy(hostname);	/* For BB agent compatibility */

		knownhostname = knownhost(hostname, hostip, ghosthandling);
		if (knownhostname == NULL) {
			knownhostname = log_ghost(hostname, sender, msg);
			if (knownhostname == NULL) goto done;
		}
		else if (*hostip) {
			/* A configured host: knownhost() found a real hosts.cfg entry, so
			   hostip is set, and its own address and name may authorise a
			   sender. Under --ghosts=allow knownhost() returns an unconfigured
			   name with no address; that must authorise nothing. */
			if (knownip) snprintf(knownip, IP_ADDR_STRLEN, "%s", hostip);
			if (knownname) *knownname = knownhostname;
		}
		hostname = knownhostname;
	}

	hosthandle = xtreeFind(rbhosts, hostname);
	if (hosthandle == xtreeEnd(rbhosts)) hwalk = NULL;
	else hwalk = xtreeData(rbhosts, hosthandle);

	if (createhost && (hosthandle == xtreeEnd(rbhosts))) {
		hwalk = create_hostlist_t(hostname, hostip);
		hostcount++;
	}

	if (testname && *testname) {
		if (alltests && (*testname == '*')) {
			*alltests = 1;
			return;
		}

		testhandle = xtreeFind(rbtests, testname);
		if (testhandle != xtreeEnd(rbtests)) twalk = xtreeData(rbtests, testhandle);

		/* Disallow new, weird test names - Note: a future version of Xymon may restrict this further and not preserve case */
		/* NB: Summary messages are stored under the pseudo-host 'summary' but have invalid test names unpacked by xymongen */
		if (!twalk && !is_summary && (strlen(testname) != strspn(testname, "abcdefghijklmnopqrstuvwxyz0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ:\\/_-")) ) {
			errprintf("Bogus message from %s: Invalid new testname '%s'\n", sender, testname);
			return;
		}
		if (createlog && (twalk == NULL)) twalk = create_testinfo(testname);
	}
	else {
		if (createlog) errprintf("Bogus message from %s: No testname '%s'\n", sender, msg);
	}

	if (origin) {
		originhandle = xtreeFind(rborigins, origin);
		if (originhandle != xtreeEnd(rborigins)) owalk = xtreeData(rborigins, originhandle);
		if (createlog && (owalk == NULL)) {
			owalk = strdup(origin);
			xtreeAdd(rborigins, owalk, owalk);
		}
	}

	if (hwalk && twalk && owalk) {
		for (lwalk = hwalk->logs; (lwalk && ((lwalk->test != twalk) || (lwalk->origin != owalk))); lwalk = lwalk->next);
		if (createlog && (lwalk == NULL)) {
			lwalk = (xymond_log_t *)calloc(1, sizeof(xymond_log_t));
			lwalk->lastchange = getcurrenttime(NULL);
			lwalk->flapchange = (flapcount > 0) ? (time_t *)calloc(flapcount, sizeof(time_t)) : NULL;
			/*
			 * Seed with the creation time, which the ring used to get free
			 * from the shared array; without it detection needs one more
			 * colour change and a new test gets an extra alert out first.
			 */
			if (flapcount > 0) lwalk->flapchange[0] = getcurrenttime(NULL);
			lwalk->pregapcolor = NO_COLOR;
			lwalk->gapreportedcolor = NO_COLOR;
			lwalk->lastreportedcolor = NO_COLOR;
			lwalk->pregapvalidity = defaultvalidity;
			lwalk->validity = defaultvalidity;
			lwalk->color = lwalk->oldcolor = lwalk->prevchangecolor = NO_COLOR;
			lwalk->host = hwalk;
			lwalk->test = twalk;
			lwalk->origin = owalk;
			lwalk->next = hwalk->logs;
			hwalk->logs = lwalk;
			if (strcmp(testname, xgetenv("PINGCOLUMN")) == 0) hwalk->pinglog = lwalk;
		}
	}

done:
	if (colstr) {
		/* The raw color, kept before the DOWNTIME rewrite below: what
		 * handle_status() receives is already blue, and prevgapcolor
		 * publishes the reporter's own word. */
		if (lwalk) lwalk->lastreportedcolor = *color;
		if ((*color == COL_RED) || (*color == COL_YELLOW) || (*color == COL_PURPLE)) {
			char *cause;

			cause = check_downtime(hostname, testname);
			if (lwalk) lwalk->downtimeactive = (cause != NULL);
			if (cause) *color = COL_BLUE;
			if (downcause) *downcause = cause;
		}
		else {
			if (lwalk) lwalk->downtimeactive = 0;
		}
	}

	if (grouplist && grp) *grouplist = strdup(grp);

	xfree(firstline);

	*host = hwalk;
	*test = twalk;
	*log = lwalk;

	MEMUNDEFINE(hostip);

	dbgprintf("<- get_hts\n");
}


void clear_cookie(xymond_log_t *log)
{
	if (!log->cookie) return;

	xtreeDelete(rbcookies, log->cookie);
	xfree(log->cookie);
	log->cookie = NULL; log->cookieexpires = 0;
}


xymond_log_t *find_cookie(char *cookie)
{
	/*
	 * Find a cookie we have issued.
	 */
	xymond_log_t *result = NULL;
	xtreePos_t cookiehandle;

	dbgprintf("-> find_cookie\n");

	cookiehandle = xtreeFind(rbcookies, cookie);
	if (cookiehandle != xtreeEnd(rbcookies)) {
		result = xtreeData(rbcookies, cookiehandle);
		if (result->cookieexpires <= getcurrenttime(NULL)) {
			clear_cookie(result);
			result = NULL;
		}
	}

	dbgprintf("<- find_cookie\n");

	return result;
}


static int changedelay(void *hinfo, int newcolor, char *testname, int currcolor)
{
	char *key, *tok, *dstr = NULL;
	int keylen, result = 0;

	/* Ignore any delays when we start with a purple status */
	if (currcolor == COL_PURPLE) return 0;

	switch (newcolor) {
	  case COL_RED: dstr = xmh_item(hinfo, XMH_DELAYRED); if (!dstr) dstr = defaultreddelay; break;
	  case COL_YELLOW: dstr = xmh_item(hinfo, XMH_DELAYYELLOW); if (!dstr) dstr = defaultyellowdelay; break;
	  default: break;
	}

	if (!dstr) return result;

	/* Check "DELAYRED=cpu:10,disk:30,ssh:20" - number is in minutes */
	keylen = strlen(testname) + 1;
	key = (char *)malloc(keylen + 1);
	sprintf(key, "%s:", testname);

	dstr = strdup(dstr);
	tok = strtok(dstr, ",");
	while (tok && (strncmp(key, tok, keylen) != 0)) tok = strtok(NULL, ",");
	if (tok) result = 60*atoi(tok+keylen); /* Convert to seconds */

	xfree(key);
	xfree(dstr);

	return result;
}

/*
 * flap_pinned_color -- hold a flapping test at the most critical level it
 * reported, so the display does not follow every oscillation.
 *
 * Purple is exempt on both sides: it is "no data", not a level. Incoming, it
 * would record a status never sent. Recorded, it outranks green/clear/blue, so
 * it would rewrite every report from a resumed test back to no-data -- and page
 * for it -- until the flap window expired.
 */
/*
 * record_flapchange -- push NOW onto the ring flap detection reads. Both the
 * flapping and the ordinary status-change paths record into it; written out
 * separately they drifted, one growing a DOWNTIME guard the other lacked.
 */
static void record_flapchange(xymond_log_t *log, time_t now)
{
	int i;

	if (flapcount <= 0) return;

	for (i = flapcount-1; (i > 0); i--)
		log->flapchange[i] = log->flapchange[i-1];
	log->flapchange[0] = now;
}


static int flap_pinned_color(int newcolor, int logcolor)
{
	if (newcolor == COL_PURPLE) return newcolor;
	if (logcolor == COL_PURPLE) return newcolor;

	return (newcolor < logcolor) ? logcolor : newcolor;
}


static int isset_noflap(void *hinfo, char *testname, char *hostname)
{
	char *tok, *dstr, *dbuf;
	int listed;

	dstr = xmh_item(hinfo, XMH_NOFLAP);
	if (!dstr) return 0; /* no 'noflap' set */

	/* Check bare noflap (disable for host) vs "noflap=test1,test2" */
	/* A bare noflap will be set equal to the key itself (usually NOFLAP) like a flag */
	if (strcmp(dstr, "NOFLAP") == 0) return 1;

	/* if not 'NOFLAP', we should receive "=test1,test2". Skip the = */
	if (*dstr == '=') dstr++;

	/* Copy first: xmh_item() points into the host's own tag buffer, and strtok()
	 * would truncate the stored list at its first comma. */
	dbuf = strdup(dstr);
	if (!dbuf) return 0;	/* OOM - don't let strtok(NULL, ...) resume stale state */

	/* Compare whole names: strncmp() over strlen(testname) made a listed entry
	 * cover its own prefixes, so "noflap=imaps" also silenced the imap test. */
	tok = strtok(dbuf, ",");
	while (tok && (strcmp(testname, tok) != 0)) tok = strtok(NULL, ",");
	listed = (tok != NULL);
	xfree(dbuf);

	if (!listed) return 0; /* specifies noflap, but this test is not in the list */

	/* do not use flapping for the test */
	dbgprintf("Ignoring flapping for %s:%s due to noflap set.\n", hostname, testname);

	return 1;
}

/*
 * Longest gap we will bridge, in report-validity periods -- two hours at the
 * default, measured from when the status went stale rather than from the last
 * report, so the silence tolerated is one validity longer again. Nothing caps
 * how long a status may sit stale, and the longer the silence the likelier
 * "red, gone, red" is two incidents, not one.
 */
#define GAPBRIDGE_VALIDITIES 4

/*
 * gap_within_window -- is a gap still short enough to carry a hold-time across?
 * Split out from the test below because a gap that fails this one can no longer
 * affect any decision, whatever color arrives next. VALIDITY is the test's
 * report validity in minutes.
 */
static int gap_within_window(time_t gaplen, int validity)
{
	/* int64_t, not time_t: validity comes from the reporter ("status+NNN"),
	 * and a large one overflows the product. Widening to time_t was enough
	 * where time_t is 64 bits and no help where it is 32 -- there
	 * 4 * 10000000 * 60 is 2400000000, past INT32_MAX, so the window came out
	 * negative and bridged nothing, not even a one-minute gap (#662). */
	return ((int64_t)gaplen <= (int64_t)GAPBRIDGE_VALIDITIES * validity * 60);
}

/*
 * holdtime_bridges -- may a test that is reporting again carry its hold-time
 * across the silence? Only if nothing suggests the status moved while we were
 * blind: same color as before, and not gone long. PREGAPCOLOR is NO_COLOR when
 * there was no gap.
 */
static int holdtime_bridges(int newcolor, int pregapcolor, time_t gaplen, int validity)
{
	if (pregapcolor == NO_COLOR) return 0;		/* no gap to bridge */
	if (newcolor != pregapcolor) return 0;		/* it changed while we were blind */

	return gap_within_window(gaplen, validity);
}


/*
 * Open or close the no-data gap that hold-time bridging rests on.
 *
 * "xymondchose" is true when the colour being recorded is not the reporter's:
 * xymond invented one because no data arrived, DOWNTIME rewrote it, or a
 * disable, a change delay, the flap pin or a modifier did. That, and not a
 * colour change, is what opens a gap -- see the caller.
 *
 * Named rather than inlined so the regression test can drive it: reaching this
 * through a live daemon means waiting out a report validity, which a test
 * cannot do.
 */
static void update_gapstate(xymond_log_t *log, int newcolor, int xymondchose,
			    int synthetic,
			    time_t now, time_t prevlastchange, int prevvalidity)
{
	if (xymondchose) {
		/*
		 * Only the first such update opens the gap; a later one would
		 * overwrite the colour to resume to with one xymond invented, which
		 * no real report could match.
		 */
		if ((log->pregapcolor == NO_COLOR) && (log->oldcolor >= 0) && (log->oldcolor < COL_COUNT)) {
			/* The range test keeps COL_CLIENT (99), which parse_color()
			 * accepts, out of colnames[] at checkpoint time. */
			log->pregapcolor = log->oldcolor;
			/* Before a gap, recorded == reported: until a real report
			 * says otherwise, the reporter's last own color is this. */
			log->gapreportedcolor = log->oldcolor;
			log->pregaplastchange = prevlastchange;
			log->pregapvalidity = prevvalidity;
			log->gapstart = now;
		}
		/*
		 * Every real report under the substitution refreshes the
		 * reporter's own color: lastreportedcolor, kept by get_hts()
		 * before the DOWNTIME rewrite (reportedcolor is already blue
		 * here). A synthetic status is xymond's own voice and moves
		 * nothing; a silent test keeps its last real word.
		 */
		if ((log->pregapcolor != NO_COLOR) && !synthetic &&
		    (log->lastreportedcolor >= 0) && (log->lastreportedcolor < COL_COUNT))
			log->gapreportedcolor = log->lastreportedcolor;
	}
	else if (log->pregapcolor != NO_COLOR) {
		/*
		 * What we are recording is the reporter's own colour again, so the
		 * gap ends whatever that colour is.
		 *
		 * Same colour as before, after a short enough gap: the problem did
		 * not go away while we could not see it, so the hold-time carries
		 * across. alerts.cfg DURATION reads this.
		 *
		 * The window is the one that applied when the gap opened, not the
		 * returning report's own promise. Sizing it from the latter let a
		 * test that fell silent while reporting every five minutes come back
		 * announcing four hours and bridge an hour of silence it had no
		 * business bridging - and the reverse rejected a gap it should have
		 * carried across.
		 */
		if (holdtime_bridges(newcolor, log->pregapcolor, (now - log->gapstart), log->pregapvalidity))
			log->lastchange = log->pregaplastchange;
		log->pregapcolor = NO_COLOR;
		log->gapreportedcolor = NO_COLOR;
	}
}

void handle_status(unsigned char *msg, char *sender, char *hostname, char *testname, char *grouplist,
		   xymond_log_t *log, int reportedcolor, char *downcause, int modifyonly, int synthetic)
{
	int validity = defaultvalidity;
	time_t now = getcurrenttime(NULL);
	time_t prevlastchange;
	/* The validity in force before this update replaces it below. A gap is
	 * sized by what the test was promising when it fell silent, not by what
	 * the report that ends the silence happens to promise. */
	int prevvalidity = log->validity;
	int msglen, issummary;
	enum alertstate_t oldalertstatus, newalertstatus;
	int delayval = 0;
	/*
	 * "reportedcolor" is what the reporter said; "newcolor" is what we decide
	 * to record. A disable, a change delay, the flap pin and a modifier all
	 * rewrite the latter below, and the gap bookkeeping needs to tell the two
	 * apart -- see there.
	 */
	int newcolor = reportedcolor;
	void *hinfo = hostinfo(hostname);

	dbgprintf("->handle_status\n");

	if (msg == NULL) {
		errprintf("handle_status got a NULL message for %s.%s, sender %s, color %s\n", 
			  textornull(hostname), textornull(testname), textornull(sender), colorname(newcolor));
		return;
	}

	msglen = strlen(msg);
	if (msglen == 0) {
		errprintf("Bogus status message for %s.%s contains no data: Sent from %s\n", 
			  textornull(hostname), textornull(testname), textornull(sender));
		return;
	}
	if (msg_data(msg, 0) == (char *)msg) {
		errprintf("Bogus status message: msg_data finds no host.test. Sent from: '%s', data:'%s'\n",
			  sender, msg);
		return;
	}

	/* XXX: TODO: Needs revisiting; get_hts() has already run, so
	 * 	we're leaving test record debris around */
	/* Check if disallowed, but let internally-generated messages through */
	/* Otherwise existing tests never go purple */
	// if ((strcmp(sender, "xymond") != 0) && !accept_test(hinfo, testname)) {
	//	dbgprintf("Rejected status message for %s.%s sent from %s\n", 
	//		  textornull(hostname), textornull(testname), textornull(sender));
	//	return;
	// }

	issummary = (log->host->hosttype == H_SUMMARY);

	if (strncmp(msg, "status+", 7) == 0) {
		validity = durationvalue(msg+7);
	}

	if (!modifyonly && log->modifiers) {
		/*
		 * Original status message - check if there is an active modifier for the color.
		 * We don't do this for status changes triggered by a "modify" command.
		 */
		modifier_t *mwalk;
		modifier_t *mlast;
		int mcolor = -1;

		mlast = NULL;
		mwalk = log->modifiers;
		while (mwalk) {
			mwalk->valid--;
			if (mwalk->valid <= 0) {
				modifier_t *zombie;

				/* Modifier no longer valid */
				zombie = mwalk;
				if (zombie->source) xfree(zombie->source);
				if (zombie->cause) xfree(zombie->cause);

				/* Remove this modifier from the list. Make sure log->modifiers is updated */
				if (mwalk == log->modifiers) log->modifiers = mwalk->next;
				/* ... link the previous entry to the next, since we're about to free the current record */
				if (mlast) mlast->next = mwalk->next;
				mwalk = mwalk->next;
				xfree(zombie);
			}
			else {
				if (mwalk->color > mcolor) mcolor = mwalk->color;
				mlast = mwalk;
				mwalk = mwalk->next;
			}
		}

		/* If there was an active modifier, this overrides the current "newcolor" status value */
		if ((mcolor != -1) && (mcolor != newcolor)) newcolor = mcolor;
	}

	/*
	 * Flap check. 
	 *
	 * We check if more than flapcount changes have occurred 
	 * within "flapthreshold" seconds. If yes, and the newcolor 
	 * is less serious than the old color, then we ignore the
	 * color change and keep the status at the more serious level.
	 */
	if (modifyonly || issummary) {
		/* Nothing */
	}
	else if ((flapcount > 0) && ((now - log->flapchange[flapcount-1]) < flapthreshold) && (!isset_noflap(hinfo, testname, hostname))) {
		if (!log->flapping) {
			errprintf("Flapping detected for %s:%s - %d changes in %ld seconds\n",
				  hostname, testname, flapcount, (long)(now - log->flapchange[flapcount-1]));
			log->flapping = 1;
			log->oldflapcolor = log->color;
			log->currflapcolor = newcolor;
		}
		else {
			log->oldflapcolor = log->currflapcolor;
			log->currflapcolor = newcolor;
		}

		/* Maintain the most critical level reported by the flapping unit. */
		newcolor = flap_pinned_color(newcolor, log->color);

		/*
		 * If the status is actually changing, but we've detected it's a
		 * flap and therefore suppress status change events, then we must
		 * record the change-time here because it won't be done in
		 * the status-change handler. Note that "lastchange" is NOT
		 * updated: the recorded color does not change, so its hold-time
		 * keeps running. Like the status-change handler, don't record
		 * anything while DOWNTIME is active.
		 */
		if (!log->downtimeactive && (log->oldflapcolor != log->currflapcolor) && (newcolor == log->color)) {
			record_flapchange(log, now);
		}
	}
	else {
		log->flapping = 0;
	}

	if (log->enabletime == DISABLED_UNTIL_OK) {
		/* The test is disabled until we get an OK status */
		if ((newcolor != COL_BLUE) && (decide_alertstate(newcolor) == A_OK)) {
			/* It's OK now - clear the disable status */
			log->enabletime = 0;
			if (log->dismsg) { xfree(log->dismsg); log->dismsg = NULL; }
			posttochannel(enadischn, channelnames[C_ENADIS], msg, sender, log->host->hostname, log, NULL);
		}
		else {
			/* Still not OK - keep it BLUE */
			newcolor = COL_BLUE;
		}
	}
	else if (log->enabletime > now) {
		/* The test is currently disabled. */
		newcolor = COL_BLUE;
	}
	else if (log->enabletime) {
		/* A disable has expired. Clear the timestamp and the message buffer */
		log->enabletime = 0;
		if (log->dismsg) { xfree(log->dismsg); log->dismsg = NULL; }
		posttochannel(enadischn, channelnames[C_ENADIS], msg, sender, log->host->hostname, log, NULL);
	}
	else {
		/* If we got a downcause, and the status is not disabled, use downcause as the disable text */
		if (log->dismsg) { xfree(log->dismsg); log->dismsg = NULL; }
		if (downcause && (newcolor == COL_BLUE)) log->dismsg = strdup(downcause);
	}

	if (log->acktime) {
		/* Handling of ack'ed tests */

		if (decide_alertstate(newcolor) == A_OK) {
			/* The test recovered. Clear the ack. */
			log->acktime = 0;
			log->maxackedcolor = 0;
		}

		if (ackeachcolor && (log->maxackedcolor < newcolor)) {
			/* Severity has increased above the one that was acked. Clear the current ack */
			log->acktime = 0;
		}

		if (log->acktime > now) {
			/* Don't need to do anything about an acked test */
		}
		else {
			/* The acknowledge has expired. Clear the timestamp and the message buffer */
			log->acktime = 0;
			log->maxackedcolor = 0;
			if (log->ackmsg) { xfree(log->ackmsg); log->ackmsg = NULL; }
		}
	}

	if (!modifyonly) {
		log->logtime = now;

		/*
		 * Decide how long this status is valid.
		 *
		 * Normally we'll just set the valid time according 
		 * to the validity of the status report.
		 *
		 * If the status is acknowledged, make it valid for the longest period
		 * of the acknowledgment and the normal validity (so an acknowledged status
		 * does not go purple because it is not being updated due to the host being down).
		 *
		 * Same tweak must be done for disabled tests.
		 */
		log->validity = validity;
		log->validtime = now + validity*60;
		if (log->acktime    && (log->acktime > log->validtime))    log->validtime = log->acktime;
		if (log->enabletime) {
			if (log->enabletime == DISABLED_UNTIL_OK) log->validtime = INT_MAX;
			else if (log->enabletime > log->validtime) log->validtime = log->enabletime;
		}
		else if ((newcolor == COL_PURPLE) && (xmh_item(hinfo, XMH_DOWNTIME) != NULL) ) {
			/*
			 * If DOWNTIME is configured, we don't want to wait the default amount of time
			 * to re-scan for validity.
			*/
			log->validtime = now + 60;
		}

		/* 
		 * If we have an existing status, check if the sender has changed.
		 * This could be an indication of a mis-configured host reporting with
		 * the wrong hostname.
		 */
		if (*(log->sender) && (strcmp(log->sender, sender) != 0)) {
			/*
			 * There are a few exceptions:
			 * - if sender is "xymond", then this is an internal update, e.g. a status going purple.
			 * - if the host has "pulldata" enabled, then the sender shows up as the host doing the
			 *   data collection, so it does not make sense to check it (thanks to Cade Robinson).
			 * - some multi-homed hosts use a random IP for sending us data.
			 */
			if ( (strcmp(log->sender, "xymond") != 0) && (strcmp(sender, "xymond") != 0) && (strcmp(sender, "0.0.0.0") != 0))  {
				if ((xmh_item(hinfo, XMH_PULLDATA) == NULL) && (xmh_item(hinfo, XMH_FLAG_MULTIHOMED) == NULL)) {
					log_multisrc(log, sender);
				}
			}
		}
		strncpy(log->sender, sender, sizeof(log->sender)-1);
		*(log->sender + sizeof(log->sender) - 1) = '\0';
		/* A new sender has no transport until its caller sets one: see set_transport() */
		*(log->transport) = '\0';
	}


	/* Handle delayed red/yellow */
	switch (newcolor) {
	  case COL_RED:
		if (log->redstart == 0) log->redstart = now;
		/*
		 * Do NOT clear yellowstart. If we changed green->red, then it is already clear. 
		 * When changing yellow->red, we may drop down to yellow again later and then we 
		 * want to count the red time as part of the yellow status.
		 * But do set yellowstart if it is 0. If we go green->red now, and then later 
		 * red->yellow, we do want it to look as if the yellow began when the red status 
		 * happened.
		 */
		if (log->yellowstart == 0) log->yellowstart = now;
		break;

	  case COL_YELLOW:
		if (log->yellowstart == 0) log->yellowstart = now;
		log->redstart = 0;	/* Clear it here, so brief red's from a yellow state does not trigger red */
		break;

	  default:
		log->yellowstart = log->redstart = 0;
		break;
	}

	if ((newcolor == COL_RED) && ((delayval = changedelay(hinfo, COL_RED, testname, log->color)) > 0)) {
		if ((now - log->redstart) >= delayval) {
			/* Time's up - we will go red */
		}
		else {
			delayval = changedelay(hinfo, COL_YELLOW, testname, log->color);
			if ((now - log->redstart) >= delayval) {
				/* The yellow delay has been passed, so go yellow */
				newcolor = COL_YELLOW;
			}
			else {
				/* Neither yellow nor red delay passed - keep current color */
				newcolor = log->color;
			}
		}
	}
	else if ((newcolor == COL_YELLOW) && ((delayval = changedelay(hinfo, COL_YELLOW, testname, log->color)) > 0)) {
		if ((now - log->yellowstart) < delayval) newcolor = log->color; /* Keep current color */
	}


	/* For the gap bookkeeping below: opening a gap records when the color we
	 * are about to stop seeing began, not when we stopped seeing it. */
	prevlastchange = log->lastchange;

	/* oldcolor is the previous report; prevchangecolor is the color held before
	 * the most recent change. A test repeating a color moves the first and not
	 * the second, which is what "what was it before this" asks for. */
	if (newcolor != log->color) log->prevchangecolor = log->color;
	log->oldcolor = log->color;
	log->color = newcolor;
	oldalertstatus = decide_alertstate(log->oldcolor);
	newalertstatus = decide_alertstate(newcolor);

	/* grouplist and log->grouplist can point to the same address.. */
	if (log->grouplist && log->grouplist != grouplist) xfree(log->grouplist);
	if (grouplist && !log->grouplist) log->grouplist = strdup(grouplist);

	if (log->acklist) {
		ackinfo_t *awalk;

		if ((oldalertstatus != A_OK) && (newalertstatus == A_OK)) {
			/* The status recovered. Set the "clearack" timer, unless it is just because we are in a DOWNTIME period */
			if (!log->downtimeactive) {
				time_t cleartime = now + ACKCLEARDELAY;
				for (awalk = log->acklist; (awalk); awalk = awalk->next) awalk->cleartime = cleartime;
			}
		}
		else if ((oldalertstatus == A_OK) && (newalertstatus != A_OK)) {
			/* The status went into a failure-mode. Any acks are revived */
			for (awalk = log->acklist; (awalk); awalk = awalk->next) awalk->cleartime = awalk->validuntil;
		}
	}

	if (msg != log->message) { /* They can be the same when called from handle_enadis() or check_purple_status() */
		char *p;

		/*
		 * Note here:
		 * - log->msgsz is the buffer size INCLUDING the final \0.
		 * - msglen is the message length WITHOUT the final \0.
		 */
		if ((log->message == NULL) || (log->msgsz == 0)) {
			/* No buffer - get one */
			log->message = (unsigned char *)malloc(msglen+1);
			memcpy(log->message, msg, msglen+1);
			log->msgsz = msglen+1;
		}
		else if (log->msgsz > msglen) {
			/* Message - including \0 - fits into the existing buffer. */
			memcpy(log->message, msg, msglen+1);
		}
		else {
			/* Message does not fit into existing buffer. Grow it. */
			log->message = (unsigned char *)realloc(log->message, msglen+1);
			memcpy(log->message, msg, msglen+1);
			log->msgsz = msglen+1;
		}

		/* Get at the test flags. They are immediately after the color */
		p = msg_data(msg, 0);
		p += strlen(colorname(newcolor));

		if (strncmp(p, " <!-- [flags:", 13) == 0) {
			char *flagstart = p+13;
			char *flagend = strchr(flagstart, ']');

			if (flagend) {
				*flagend = '\0';
				if (log->testflags == NULL)
					log->testflags = strdup(flagstart);
				else if (strlen(log->testflags) >= strlen(flagstart))
					strcpy(log->testflags, flagstart);
				else {
					/* strcpy writes strlen()+1 bytes; size the buffer for the NUL too. */
					log->testflags = realloc(log->testflags, strlen(flagstart) + 1);
					strcpy(log->testflags, flagstart);
				}
				*flagend = ']';
			}
		}
	}

	/* If in an alert state, we may need to generate a cookie */
	if (newalertstatus == A_ALERT) {
		if (log->cookieexpires < now) {
			int newcookie;
			char scookie[10];

			clear_cookie(log);

			/* Need to ensure that cookies are unique, hence the loop */
			do {
				newcookie = (random() % 1000000);
				sprintf(scookie, "%d", newcookie);
			} while (find_cookie(scookie));

			log->cookie = strdup(scookie);
			xtreeAdd(rbcookies, log->cookie, log);

			/*
			 * This is fundamentally flawed. The cookie should be generated by
			 * the alert module, because it may not be sent to the user for
			 * a long time, depending on the alert configuration.
			 * That's for later - for now, we'll just give it a long enough 
			 * lifetime so that cookies will be valid.
			 */
			log->cookieexpires = now + defaultcookietime; /* 1 day by default */
		}
	}
	else {
		/* Not alert state, so clear any cookies */
		if (log->cookie) clear_cookie(log);
	}

	if (!issummary && (!log->histsynced || (log->oldcolor != newcolor))) {
		/*
		 * Change of color goes to the status-change channel.
		 */
		dbgprintf("posting to stachg channel: host=%s, test=%s\n", hostname, testname);
		posttochannel(stachgchn, channelnames[C_STACHG], msg, sender, hostname, log, NULL);
		log->histsynced = 1;

		/*
		 * Don't update the log->lastchange timestamp while DOWNTIME is active.
		 * (It is only seen as active if the color has been forced BLUE).
		 */
		if (!log->downtimeactive && (log->oldcolor != newcolor)) {
			if (log->host->clientmsgs && (newalertstatus == A_ALERT) && log->test->clientsave) {
				posttochannel(clichgchn, channelnames[C_CLICHG], msg, sender,
						hostname, log, NULL);
			}

			/* We keep track of flaps, so update the change-time table */
			record_flapchange(log, now);

			log->lastchange = now;
			log->statuschangecount++;
		}
	}

	/*
	 * Deliberately outside the test above: whether we can see the reporter's
	 * own color has nothing to do with whether that color changed, nor with
	 * DOWNTIME, which hides it just as a silence does. Keying the gap on a
	 * color change leaves it open when a test resumes with the color xymond
	 * invented -- that report moves nothing, so nothing in there runs -- and
	 * a later change then bridges across a period the test was demonstrably
	 * reporting.
	 */
	if (!issummary)
		update_gapstate(log, newcolor,
				(synthetic || log->downtimeactive || (newcolor != reportedcolor)),
				synthetic,
				now, prevlastchange, prevvalidity);

	if (!issummary) {
		if (newalertstatus == A_ALERT) {
			/* Status is critical, send alerts */
			dbgprintf("posting alert to page channel\n");

			log->activealert = 1;
			posttochannel(pagechn, channelnames[C_PAGE], msg, sender, hostname, log, NULL);
		}
		else if (log->activealert && (oldalertstatus != A_OK) && (newalertstatus == A_OK)) {
			/* Status has recovered, send recovery notice */
			dbgprintf("posting recovery to page channel\n");

			log->activealert = 0;
			posttochannel(pagechn, channelnames[C_PAGE], msg, sender, hostname, log, NULL);
		}
		else if (log->activealert && (log->oldcolor != newcolor)) {
			/* 
			 * Status is in-between critical and recovered, but we do have an
			 * active alert for this status. So tell the pager module that the
			 * color has changed.
			 */
			dbgprintf("posting color change to page channel\n");
			posttochannel(pagechn, channelnames[C_PAGE], msg, sender, hostname, log, NULL);
		}
	}

	dbgprintf("posting to status channel\n");
	posttochannel(statuschn, channelnames[C_STATUS], msg, sender, hostname, log, NULL);

	dbgprintf("<-handle_status\n");
	return;
}

void handle_meta(char *msg, xymond_log_t *log)
{
	/*
	 * msg has the format "meta HOST.TEST metaname\nmeta-value\n"
	 */
	char *metaname = NULL, *eoln, *line1 = NULL;
	htnames_t *nwalk;
	xymond_meta_t *mwalk;

	dbgprintf("-> handle_meta\n");

	eoln = strchr(msg, '\n'); 
	if (eoln) {
		char *tok;

		*eoln = '\0'; 
		line1 = strdup(msg);
		*eoln = '\n';

		tok = strtok(line1, " ");		/* "meta" */
		if (tok) tok = strtok(NULL, " ");	/* "host.test" */
		if (tok) tok = strtok(NULL, " ");	/* metaname */
		if (tok) metaname = tok;
	}
	if (!metaname) {
		if (line1) xfree(line1);
		errprintf("Malformed 'meta' message: '%s'\n", msg);
		return;
	}

	for (nwalk = metanames; (nwalk && strcmp(nwalk->name, metaname)); nwalk = nwalk->next) ;
	if (nwalk == NULL) {
		nwalk = (htnames_t *)malloc(sizeof(htnames_t));
		nwalk->name = strdup(metaname);
		nwalk->next = metanames;
		metanames = nwalk;
	}

	for (mwalk = log->metas; (mwalk && (mwalk->metaname != nwalk)); mwalk = mwalk->next);
	if (mwalk == NULL) {
		mwalk = (xymond_meta_t *)malloc(sizeof(xymond_meta_t));
		mwalk->metaname = nwalk;
		mwalk->value = strdup(eoln+1);
		mwalk->next = log->metas;
		log->metas = mwalk;
	}
	else {
		if (mwalk->value) xfree(mwalk->value);
		mwalk->value = strdup(eoln+1);
	}

	if (line1) xfree(line1);

	dbgprintf("<- handle_meta\n");
}

void handle_modify(char *msg, xymond_log_t *log, int color)
{
	char *tok, *sourcename, *cause;
	modifier_t *mwalk;
	int newcolor;

	/* "modify HOSTNAME.TESTNAME COLOR SOURCE CAUSE ..." */
	dbgprintf("->handle_modify\n");

	sourcename = cause = NULL;
	tok = strtok(msg, " "); /* Skip "modify" */
	if (tok) tok = strtok(NULL, " "); /* Skip HOSTNAME.TESTNAME */
	if (tok) tok = strtok(NULL, " "); /* Skip COLOR */
	if (tok) sourcename = strtok(NULL, " ");
	if (sourcename) cause = strtok(NULL, "\r\n");

	if (cause) {
		/* Got all tokens - find the modifier, if this is just an update */
		for (mwalk = log->modifiers; (mwalk && strcmp(mwalk->source, sourcename)); mwalk = mwalk->next);

		if ((color >= 0) && (color < COL_COUNT)) {
			if (!mwalk) {
				/* New modifier record */
				mwalk = (modifier_t *)calloc(1, sizeof(modifier_t));
				mwalk->source = strdup(sourcename);
				mwalk->next = log->modifiers;
				log->modifiers = mwalk;
			}

			mwalk->color = color;
			mwalk->valid = 2;
			if (mwalk->cause) xfree(mwalk->cause);
			mwalk->cause = (char *)malloc(strlen(cause) + 10); /* 10 for maxlength of colorname + markers */
			sprintf(mwalk->cause, "&%s %s\n", colnames[mwalk->color], cause);
		}

		/*
		 * See if there's a change of color because of this modification.
		 *
		 * We must determine the color based ONLY on the modifications that
		 * have been reported.
		 * The reason we don't include the original status color in the scan
		 * is because the modifiers override the original status - and they
		 * can make it both worse (green -> red) or better (red -> green).
		 *
		 * So we simply decide what's the worst modifier we have, and if it
		 * is different than the original status color, we trigger a change.
		 */
		for (newcolor=color, mwalk=log->modifiers; (mwalk); mwalk = mwalk->next) {
			if (mwalk->valid <= 0) continue;
			if (mwalk->color > newcolor) newcolor = mwalk->color;
		}

		if (newcolor != log->color) {
			/* Color change - trigger a status update */
			handle_status(log->message, log->sender,
				log->host->hostname, log->test->name, log->grouplist, log, newcolor, NULL, 1, 1);
		}
	}

	dbgprintf("<-handle_modify\n");
}


void handle_data(char *msg, char *sender, char *origin, char *hostname, char *testname)
{
	void *hi;
	char *chnbuf;
	int buflen = 0;
	char *classname, *pagepath;

	dbgprintf("->handle_data\n");

	hi = hostinfo(hostname);
	classname = (hi ? xmh_item(hi, XMH_CLASS) : NULL);
	pagepath = (hi ? xmh_item(hi, XMH_ALLPAGEPATHS) : "");

	if (origin) buflen += strlen(origin); else dbgprintf("   origin is NULL\n");
	if (hostname) buflen += strlen(hostname); else dbgprintf("  hostname is NULL\n");
	if (testname) buflen += strlen(testname); else dbgprintf("  testname is NULL\n");
	if (classname) buflen += strlen(classname);
	if (pagepath) buflen += strlen(pagepath);
	if (msg) buflen += strlen(msg); else dbgprintf("  msg is NULL\n");
	buflen += 6;

	chnbuf = (char *)malloc(buflen);
	snprintf(chnbuf, buflen, "%s|%s|%s|%s|%s\n%s", 
		 (origin ? origin : ""), 
		 (hostname ? hostname : ""), 
		 (testname ? testname : ""), 
		 (classname ? classname : ""),
		 (pagepath ? pagepath : ""),
		 msg);

	posttochannel(datachn, channelnames[C_DATA], msg, sender, hostname, NULL, chnbuf);
	xfree(chnbuf);
	dbgprintf("<-handle_data\n");
}

void handle_notes(char *msg, char *sender, char *hostname)
{
	dbgprintf("->handle_notes\n");
	posttochannel(noteschn, channelnames[C_NOTES], msg, sender, hostname, NULL, NULL);
	dbgprintf("<-handle_notes\n");
}

void handle_usermsg(char *msg, char *sender, char *hostname)
{
	dbgprintf("->handle_usermsg\n");
	posttochannel(userchn, channelnames[C_USER], msg, sender, hostname, NULL, NULL);
	dbgprintf("<-handle_usermsg\n");
}

/*
 * oksender_addr() for a message about the host hostname (its hosts.cfg name)
 * from the connection msg. Where a host may send from its own hosts.cfg
 * address, it may also send over TLS with a verified client certificate
 * that names it in its subjectAltName.
 */
static int oksender_host(sender_t *oklist, char *targetip, char *hostname, conn_t *msg, char *msgbuf)
{
#ifdef HAVE_OPENSSL
	if (oklist && hostname && msg->ssl && xymontls_peer_has_name(msg->ssl, hostname)) return 1;
#endif
	return oksender_addr(oklist, targetip, (struct sockaddr *)&msg->addr, msgbuf);
}

/*
 * How a message reached us: the TLS version ("TLSv1.3"), with " cert" when a
 * verified client certificate names the host; "plaintext"; or "local" for one
 * that did not come over a connection (the backfeed queue, a scheduled task).
 * Shown by the xymondboard "transport" field and on the status page. It is
 * information only: nothing alerts or changes color on it.
 */
static void transport_text(char *buf, size_t bufsz, conn_t *msg, char *hostname)
{
	if (msg->sock < 0) {
		snprintf(buf, bufsz, "%s", "local");
		return;
	}
#ifdef HAVE_OPENSSL
	if (msg->ssl) {
		snprintf(buf, bufsz, "%s%s", SSL_get_version(msg->ssl),
			 ((hostname && xymontls_peer_has_name(msg->ssl, hostname)) ? " cert" : ""));
		return;
	}
#endif
	snprintf(buf, bufsz, "%s", "plaintext");
}

/*
 * Set a status's transport after handle_status(). A status relayed with a
 * "Status message received from" line -- the ones xymond_client derives from
 * a host's client message (cpu, disk, memory, procs ...), or one passed on by
 * a proxy -- did not come from the host over this connection, so it takes the
 * transport of the host's last client message instead, or none.
 */
static void set_transport(xymond_log_t *log, conn_t *msg, xymond_hostlist_t *h, int relayed)
{
	if (relayed)
		snprintf(log->transport, sizeof(log->transport), "%s", h->clienttransport);
	else
		transport_text(log->transport, sizeof(log->transport), msg, h->hostname);
}

void handle_enadis(int enabled, conn_t *msg, char *sender)
{
	char *firstline = NULL, *hosttest = NULL, *durstr = NULL, *txtstart = NULL;
	char *hname = NULL, *tname = NULL;
	time_t expires = 0;
	int alltests = 0;
	xtreePos_t hosthandle, testhandle;
	xymond_hostlist_t *hwalk = NULL;
	testinfo_t *twalk = NULL;
	xymond_log_t *log;
	char *p;
	char hostip[IP_ADDR_STRLEN];

	dbgprintf("->handle_enadis\n");

	MEMDEFINE(hostip);

	p = strchr(msg->buf, '\n'); if (p) *p = '\0';
	firstline = strdup(msg->buf);
	if (p) *p = '\n';

	p = strtok(firstline, " \t");
	if (p) hosttest = strtok(NULL, " \t");
	if (hosttest) durstr = strtok(NULL, " \t");
	if (!hosttest) {
		errprintf("Invalid enable/disable from %s - no host/test specified\n", sender);
		goto done;
	}

	if (!enabled) {
		if (durstr) {
			if (strcmp(durstr, "-1") == 0) {
				expires = DISABLED_UNTIL_OK;
			}
			else {
				int expirerounding;

				expires = 60*durationvalue(durstr) + getcurrenttime(NULL);

				/* If "expires" is not on the ":00" seconds, bump expire time to next whole minute */
				expirerounding = (60 - (expires % 60));
				if (expirerounding < 60) expires += expirerounding;
			}

			txtstart = msg->buf + (durstr + strlen(durstr) - firstline);
			txtstart += strspn(txtstart, " \t\r\n");
			if (*txtstart == '\0') txtstart = "(No reason given)";
		}
		else {
			errprintf("Invalid disable from %s - no duration specified\n", sender);
			goto done;
		}
	}

	p = hosttest + strlen(hosttest) - 1;
	if (*p == '*') {
		/* It ends with a '*' so assume this is for all tests */
		alltests = 1;
		*p = '\0';
		p--;
		if (*p == '.') *p = '\0';
	}
	else {
		/* No wildcard -> get the test name */
		p = strrchr(hosttest, '.');
		if (p == NULL) goto done; /* "enable foo" ... surely you must be joking. */
		*p = '\0';
		tname = (p+1);
	}
	uncommafy(hosttest);
	hname = knownhost(hosttest, hostip, ghosthandling);
	if (hname == NULL) goto done;

	hosthandle = xtreeFind(rbhosts, hname);
	if (hosthandle == xtreeEnd(rbhosts)) {
		/* Unknown host */
		goto done;
	}
	else hwalk = xtreeData(rbhosts, hosthandle);

	if (!oksender_host(maintsenders,
		      ((strcmp(hwalk->ip, "0.0.0.0") != 0) ? hwalk->ip : NULL),
		      hwalk->hostname, msg, msg->buf)) goto done;

	if (tname) {
		testhandle = xtreeFind(rbtests, tname);
		if (testhandle == xtreeEnd(rbtests)) {
			/* Unknown test */
			goto done;
		}
		else twalk = xtreeData(rbtests, testhandle);
	}

	if (enabled) {
		/* Enable is easy - just clear the enabletime */
		if (alltests) {
			for (log = hwalk->logs; (log); log = log->next) {
				log->enabletime = 0;
				if (log->dismsg) {
					xfree(log->dismsg);
					log->dismsg = NULL;
				}
				posttochannel(enadischn, channelnames[C_ENADIS], msg->buf, sender, log->host->hostname, log, NULL);
			}
		}
		else {
			for (log = hwalk->logs; (log && (log->test != twalk)); log = log->next) ;
			if (log) {
				log->enabletime = 0;
				if (log->dismsg) {
					xfree(log->dismsg);
					log->dismsg = NULL;
				}
				posttochannel(enadischn, channelnames[C_ENADIS], msg->buf, sender, log->host->hostname, log, NULL);
			}
		}
	}
	else {
		/* disable code goes here */

		if (alltests) {
			for (log = hwalk->logs; (log); log = log->next) {
				log->enabletime = expires;
				log->validtime = (expires == DISABLED_UNTIL_OK) ? INT_MAX : log->validtime;
				if (txtstart) {
					if (log->dismsg) xfree(log->dismsg);
					log->dismsg = strdup(txtstart);
				}
				posttochannel(enadischn, channelnames[C_ENADIS], msg->buf, sender, log->host->hostname, log, NULL);
				/* Trigger an immediate status update */
				handle_status(log->message, sender, log->host->hostname, log->test->name, log->grouplist, log, COL_BLUE, NULL, 0, 1);
			}
		}
		else {
			for (log = hwalk->logs; (log && (log->test != twalk)); log = log->next) ;
			if (log) {
				log->enabletime = expires;
				log->validtime = (expires == DISABLED_UNTIL_OK) ? INT_MAX : log->validtime;
				if (txtstart) {
					if (log->dismsg) xfree(log->dismsg);
					log->dismsg = strdup(txtstart);
				}
				posttochannel(enadischn, channelnames[C_ENADIS], msg->buf, sender, log->host->hostname, log, NULL);

				/* Trigger an immediate status update */
				handle_status(log->message, sender, log->host->hostname, log->test->name, log->grouplist, log, COL_BLUE, NULL, 0, 1);
			}
		}

	}

done:
	MEMUNDEFINE(hostip);
	xfree(firstline);

	dbgprintf("<-handle_enadis\n");

	return;
}


void handle_ack(char *msg, char *sender, xymond_log_t *log, int duration)
{
	char *p;

	dbgprintf("->handle_ack\n");

	log->acktime = getcurrenttime(NULL)+duration*60;
	if (log->color > log->maxackedcolor) log->maxackedcolor = log->color;
	if (log->validtime < log->acktime) log->validtime = log->acktime;

	p = msg;
	p += strspn(p, " \t");			/* Skip the space ... */
	p += strspn(p, "-0123456789");		/* and the cookie ... */
	p += strspn(p, " \t");			/* and the space ... */
	p += strspn(p, "0123456789hdwmy");	/* and the duration ... */
	p += strspn(p, " \t");			/* and the space ... */
	log->ackmsg = strdup(p);

	/* Tell the pagers */
	posttochannel(pagechn, "ack", log->ackmsg, sender, log->host->hostname, log, NULL);

	dbgprintf("<-handle_ack\n");
	return;
}

void handle_ackinfo(char *msg, char *sender, xymond_log_t *log)
{
	int level = -1;
	time_t validuntil = -1, itemval;
	time_t received = getcurrenttime(NULL);
	char *ackedby = NULL, *ackmsg = NULL;
	char *tok, *item;
	int itemno = 0;

	tok = msg;
	while (tok) {
		tok += strspn(tok, " \t\n");
		item = tok; itemno++;
		tok = strchr(tok, '\n'); if (tok) { *tok = '\0'; tok++; }

		switch (itemno) {
		  case 1: break; /* First line has just the HOST.TEST */
		  case 2: level = atoi(item); break;
		  case 3: itemval = atoi(item); 
			  if (itemval == -1) itemval = 365*24*60*60; /* 1 year */
			  validuntil = received + itemval; 
			  break;
		  case 4: ackedby = strdup(item); break;
		  case 5: ackmsg = strdup(item); break;
		}
	}

	if ((level >= 0) && (validuntil > received) && ackedby && ackmsg) {
		ackinfo_t *newack;
		int isnew;

		dbgprintf("Got ackinfo: Level=%d,until=%d,ackby=%s,msg=%s\n", level, validuntil, ackedby, ackmsg);

		/* See if we already have this ack in the list */
		for (newack = log->acklist; (newack && ((level != newack->level) || strcmp(newack->ackedby, ackedby))); newack = newack->next);

		isnew = (newack == NULL);
		dbgprintf("This ackinfo is %s\n", (isnew ? "new" : "old"));
		if (isnew) {
			dbgprintf("Creating new ackinfo record\n");
			newack = (ackinfo_t *)malloc(sizeof(ackinfo_t));
		}
		else {
			/* Drop the old data so we don't leak memory */
			dbgprintf("Dropping old ackinfo data: From %s, msg=%s\n", newack->ackedby, newack->msg);
			if (newack->ackedby) xfree(newack->ackedby); 
			if (newack->msg) xfree(newack->msg);
		}

		newack->level = level;
		newack->received = received;
		newack->validuntil = newack->cleartime = validuntil;
		newack->ackedby = ackedby;
		newack->msg = ackmsg;

		if (isnew) {
			newack->next = log->acklist;
			log->acklist = newack;
		}

		if (ackinfologfd) {
			char timestamp[25];

			strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", localtime(&received));
			fprintf(ackinfologfd, "%s %s %s %s %d %d %d %d %s\n",
				timestamp, log->host->hostname, log->test->name,
				newack->ackedby, newack->level, 
				(int)log->lastchange, (int)newack->received, (int)newack->validuntil,
				nlencode(newack->msg));
			fflush(ackinfologfd);
		}
	}
	else {
		if (ackedby) xfree(ackedby);
		if (ackmsg) xfree(ackmsg);
	}
}

void handle_notify(char *msg, char *sender, char *hostname, char *testname)
{
	char *msgtext, *pagepath;
	strbuffer_t *channelmsg;
	void *hi;

	dbgprintf("-> handle_notify\n");

	hi = hostinfo(hostname);
	msgtext = msg_data(msg, 0);

	/*
	 * The buffer was a fixed 1024 bytes of slack over the message text, with
	 * the hostname, the testname and the pagepath list written into it as
	 * well. None of those is bounded, and the list least of all - it carries
	 * a path for every page the host is on - so a host on enough pages wrote
	 * past the allocation.
	 *
	 * Build it in a strbuffer instead. Adding up the fields and counting the
	 * separators in a format string by hand is the step that was wrong, and a
	 * corrected hand-count is still a hand-count; this has no count to get
	 * wrong.
	 *
	 * The empty-string fallbacks are not defensive padding: addtobuffer_many()
	 * stops at its first NULL argument, so one NULL field does not leave a
	 * gap, it truncates the message there. The pagepath is the one to watch -
	 * guarding only the hostinfo lookup would let a NULL from xmh_item() take
	 * the newline and the whole alert text with it - and posttochannel() and
	 * handle_data() guard that same return the same way.
	 */
	channelmsg = newstrbuffer(0);
	if (channelmsg == NULL) {
		/* newstrbuffer() has logged the failure. */
		dbgprintf("<- handle_notify (allocation failed)\n");
		return;
	}

	/*
	 * Read the pagepath here rather than earlier: it points into a static
	 * strbuffer inside xmh_item(), so the less far that pointer is carried,
	 * the less there is to go wrong if a call is ever inserted above it.
	 */
	pagepath = (hi ? xmh_item(hi, XMH_ALLPAGEPATHS) : NULL);

	addtobuffer_many(channelmsg,
		(hostname ? hostname : ""), "|",
		(testname ? testname : ""), "|",
		(pagepath ? pagepath : ""), "\n",
		(msgtext ? msgtext : ""), NULL);

	/* Tell the pagers */
	posttochannel(pagechn, "notify", msg, sender, hostname, NULL, STRBUF(channelmsg));

	freestrbuffer(channelmsg);

	dbgprintf("<- handle_notify\n");
	return;
}

/*
 * Issue #201: log when a section vanishes between one collector's consecutive
 * reports - the client changed what it collects (e.g. a class flip), so the
 * columns it fed will go purple although the host keeps reporting. Diagnostic
 * only; per-collector scope keeps sub-collector purges from triggering it.
 */
/*
 * Take a returning report into an existing collector entry, and stamp it.
 *
 * An entry that has outlived MAX_SUBCLIENT_LIFETIME would have been purged had
 * this report not arrived first, so its section list describes a report that no
 * longer counts. Comparing against it announces every section as vanished the
 * moment a slow collector comes back - the opposite of the intent, which is to
 * say nothing when a collector was purged between runs. Drop the list so the
 * returning report becomes the new baseline.
 *
 * Named rather than inlined into the caller so the regression test can drive
 * this decision with timestamps of its own: waiting out MAX_SUBCLIENT_LIFETIME
 * is not something a test can do.
 */
static void clientmsg_refresh(clientmsg_list_t *cwalk, time_t now)
{
	if (cwalk->sections && ((cwalk->timestamp + MAX_SUBCLIENT_LIFETIME) < now)) {
		xfree(cwalk->sections);
		cwalk->sections = NULL;
	}
	cwalk->timestamp = now;
}

static void update_clientsections(xymond_hostlist_t *hwalk, clientmsg_list_t *cwalk)
{
	strbuffer_t *nb;
	char *p, *newset, *tok;

	nb = newstrbuffer(0);
	addtobuffer(nb, "\n");
	p = cwalk->msg;
	while ((p = strstr(p, "\n[")) != NULL) {
		char *nend = strchr(p+2, ']');
		char *eoln = strchr(p+2, '\n');

		if (!nend) break;
		/* A section header is exactly "[name]" alone on its line. logfetch
		 * mangles data lines beginning with '[', but be strict anyway. */
		if (eoln && (eoln < nend)) { p = eoln; continue; }
		if ((*(nend+1) != '\n') && (*(nend+1) != '\r') && (*(nend+1) != '\0')) { p = nend; continue; }
		*nend = '\0'; addtobuffer(nb, p+2); addtobuffer(nb, "\n"); *nend = ']';
		p = nend;
	}
	newset = STRBUF(nb);

	if (cwalk->sections && (strcmp(cwalk->sections, newset) == 0)) {
		/* No change - the common case */
		freestrbuffer(nb);
		return;
	}

	if (cwalk->sections) {
		strbuffer_t *gone = NULL;

		tok = strtok(cwalk->sections, "\n");	/* Destructive is fine - replaced below */
		while (tok) {
			int missing = 1;

			/* newset entries are framed by newlines, so match "\ntok\n" in place */
			for (p = strstr(newset, tok); (p && missing); p = strstr(p+1, tok)) {
				if ((*(p-1) == '\n') && (*(p+strlen(tok)) == '\n')) missing = 0;
			}
			if (missing) {
				if (!gone) gone = newstrbuffer(0); else addtobuffer(gone, "], [");
				addtobuffer(gone, tok);
			}
			tok = strtok(NULL, "\n");
		}

		if (gone) {
			errprintf("Client report change: host '%s'%s%s no longer sends section(s) [%s] - columns fed by them will go purple although the host keeps reporting; if intentional (e.g. an OS/class change), retire them with 'xymon drop %s <testname>'\n",
				  hwalk->hostname,
				  (*cwalk->collectorid ? " collector " : ""), cwalk->collectorid,
				  STRBUF(gone), hwalk->hostname);
			freestrbuffer(gone);
		}

		xfree(cwalk->sections);
	}

	cwalk->sections = grabstrbuffer(nb);
}

void handle_client(char *msg, char *sender, char *hostname, char *collectorid, 
		   char *clientos, char *clientclass)
{
	char *chnbuf, *theclass;
	int msglen, buflen = 0;
	xtreePos_t hosthandle;
	xymond_hostlist_t *hwalk = NULL;
	clientmsg_list_t *cwalk, *chead, *ctail, *czombie;

	dbgprintf("->handle_client\n");

	/* Default class is the OS */
	if (!collectorid) collectorid = "";
	theclass = (clientclass ? clientclass : clientos);
	buflen += strlen(hostname) + strlen(clientos) + strlen(theclass) + strlen(collectorid);
	if (msg) { msglen = strlen(msg); buflen += msglen; } else { dbgprintf("  msg is NULL\n"); return; }
	buflen += 6;

	if (clientsavemem) {
		hosthandle = xtreeFind(rbhosts, hostname);
		if (hosthandle != xtreeEnd(rbhosts)) {
			hwalk = xtreeData(rbhosts, hosthandle);

			for (cwalk = hwalk->clientmsgs; (cwalk && strcmp(cwalk->collectorid, collectorid)); cwalk = cwalk->next) ;
			if (cwalk) {
				if (strlen(cwalk->msg) >= msglen)
					strcpy(cwalk->msg, msg);
				else {
					xfree(cwalk->msg);
					cwalk->msg = strdup(msg);
				}
			}
			else {
				cwalk = (clientmsg_list_t *)calloc(1, sizeof(clientmsg_list_t));
				cwalk->collectorid = strdup(collectorid);
				cwalk->next = hwalk->clientmsgs;
				hwalk->clientmsgs = cwalk;
				cwalk->msg = strdup(msg);
			}

			hwalk->clientmsgtstamp = gettimer();
			clientmsg_refresh(cwalk, hwalk->clientmsgtstamp);

			update_clientsections(hwalk, cwalk);	/* Issue #201: log vanished sections */

			/* Purge any outdated client sub-messages */
			chead = ctail = NULL;
			cwalk = hwalk->clientmsgs; 
			while (cwalk) {
				if ((cwalk->timestamp + MAX_SUBCLIENT_LIFETIME) < hwalk->clientmsgtstamp) {
					/* This entry has expired */
					czombie = cwalk;
					cwalk = cwalk->next;
					xfree(czombie->msg);
					xfree(czombie->collectorid);
					if (czombie->sections) xfree(czombie->sections);
					xfree(czombie);
				}
				else {
					if (ctail) {
						ctail->next = cwalk; 
						ctail = cwalk; 
					} 
					else { 
						chead = ctail = cwalk; 
					}

					cwalk = cwalk->next;
					ctail->next = NULL;
				}
			}
			hwalk->clientmsgs = chead;
		}
	}

	if (hwalk && hwalk->hostdatasaveexpires) {
		if (hwalk->hostdatasaveexpires > gettimer()) post_clientdata_to_clichg(sender, hwalk);
		hwalk->hostdatasaveexpires = 0;
	}

	chnbuf = (char *)malloc(buflen);
	snprintf(chnbuf, buflen, "%s|%s|%s|%s\n%s", hostname, clientos, theclass, collectorid, msg);
	posttochannel(clientchn, channelnames[C_CLIENT], msg, sender, hostname, NULL, chnbuf);
	xfree(chnbuf);
	dbgprintf("<-handle_client\n");
}


void flush_acklist(xymond_log_t *zombie, int flushall)
{
	ackinfo_t *awalk, *newhead = NULL, *newtail = NULL;
	time_t now = getcurrenttime(NULL);

	awalk = zombie->acklist;
	while (awalk) {
		ackinfo_t *tmp = awalk;
		awalk = awalk->next;

		if (flushall || (tmp->cleartime < now) || (tmp->validuntil < now)) {
			if (tmp->ackedby) xfree(tmp->ackedby);
			if (tmp->msg) xfree(tmp->msg);
			xfree(tmp);
		}
		else {
			/* We have a record we want to keep */
			if (newhead == NULL) {
				newhead = newtail = tmp;
			}
			else {
				newtail->next = tmp;
				newtail = tmp;
			}
		}
	}

	if (newtail) newtail->next = NULL;
	zombie->acklist = newhead;
}

char *acklist_string(xymond_log_t *log, int level)
{
	static strbuffer_t *res = NULL;
	ackinfo_t *awalk;
	char numbers[64];

	if (log->acklist == NULL) return NULL;

	if (res) clearstrbuffer(res); else res = newstrbuffer(0);

	/*
	 * Each entry goes into the growing buffer as it is, its newline last.
	 * Formatted into a 512-byte buffer first, a longer one was cut and lost
	 * its newline, and the next entry ran on in the same line: a reader saw
	 * one acknowledgement where there were two.
	 */
	for (awalk = log->acklist; (awalk); awalk = awalk->next) {
		if ((level != -1) && (awalk->level != level)) continue;
		snprintf(numbers, sizeof(numbers), "%d:%d:%d:",
			 (int)awalk->received, (int)awalk->validuntil, awalk->level);
		addtobuffer(res, numbers);
		addtobuffer(res, awalk->ackedby);
		addtobuffer(res, ":");
		addtobuffer(res, awalk->msg);
		addtobuffer(res, "\n");
	}

	return STRBUF(res);
}

void free_log_t(xymond_log_t *zombie)
{
	xymond_meta_t *mwalk, *mtmp;
	modifier_t *modwalk, *modtmp;

	dbgprintf("-> free_log_t\n");

	mwalk = zombie->metas;
	while (mwalk) {
		mtmp = mwalk;
		mwalk = mwalk->next;

		if (mtmp->value) xfree(mtmp->value);
		xfree(mtmp);
	}

	modwalk = zombie->modifiers;
	while (modwalk) {
		modtmp = modwalk;
		modwalk = modwalk->next;

		if (modtmp->source) xfree(modtmp->source);
		if (modtmp->cause) xfree(modtmp->cause);
		xfree(modtmp);
	}

	if (zombie->message) xfree(zombie->message);
	if (zombie->dismsg) xfree(zombie->dismsg);
	if (zombie->ackmsg) xfree(zombie->ackmsg);
	if (zombie->grouplist) xfree(zombie->grouplist);
	if (zombie->flapchange) xfree(zombie->flapchange);
	if (zombie->testflags) xfree(zombie->testflags);
	flush_acklist(zombie, 1);
	xfree(zombie);
	dbgprintf("<- free_log_t\n");
}

void handle_dropnrename(enum droprencmd_t cmd, char *sender, char *hostname, char *n1, char *n2)
{
	char hostip[IP_ADDR_STRLEN];
	xtreePos_t hosthandle, testhandle;
	xymond_hostlist_t *hwalk;
	testinfo_t *twalk, *newt;
	xymond_log_t *lwalk;
	char *marker = NULL;
	char *canonhostname;

	dbgprintf("-> handle_dropnrename\n");
	MEMDEFINE(hostip);

	{
		/*
		 * We pass drop- and rename-messages to the workers, whether 
		 * we know about this host or not. It could be that the drop command
		 * arrived after we had already re-loaded the hosts.cfg file, and 
		 * so the host is no longer known by us - but there is still some
		 * data stored about it that needs to be cleaned up.
		 */

		char *msgbuf = (char *)malloc(20 + strlen(hostname) + (n1 ? strlen(n1) : 0) + (n2 ? strlen(n2) : 0));

		*msgbuf = '\0';
		switch (cmd) {
		  case CMD_DROPTEST:
			marker = "droptest";
			sprintf(msgbuf, "%s|%s", hostname, n1);
			break;
		  case CMD_DROPHOST:
			marker = "drophost";
			sprintf(msgbuf, "%s", hostname);
			break;
		  case CMD_RENAMEHOST:
			marker = "renamehost";
			sprintf(msgbuf, "%s|%s", hostname, n1);
			break;
		  case CMD_RENAMETEST:
			marker = "renametest";
			sprintf(msgbuf, "%s|%s|%s", hostname, n1, n2);
			break;
		  case CMD_DROPSTATE:
			marker = "dropstate";
			sprintf(msgbuf, "%s", hostname);
			break;
		}

		if (strlen(msgbuf)) {
			/* Tell the workers */
			posttochannel(statuschn, marker, NULL, sender, NULL, NULL, msgbuf);
			posttochannel(stachgchn, marker, NULL, sender, NULL, NULL, msgbuf);
			posttochannel(pagechn, marker, NULL, sender, NULL, NULL, msgbuf);
			posttochannel(datachn, marker, NULL, sender, NULL, NULL, msgbuf);
			posttochannel(noteschn, marker, NULL, sender, NULL, NULL, msgbuf);
			posttochannel(enadischn, marker, NULL, sender, NULL, NULL, msgbuf);
			posttochannel(clientchn, marker, NULL, sender, NULL, NULL, msgbuf);
			posttochannel(clichgchn, marker, NULL, sender, NULL, NULL, msgbuf);
			posttochannel(userchn, marker, NULL, sender, NULL, NULL, msgbuf);
		}

		xfree(msgbuf);
	}


	/*
	 * Now clean up our internal state info, if there is any.
	 * NB: knownhost() may return NULL, if the hosts.cfg file was re-loaded before
	 * we got around to cleaning up a host.
	 */
	canonhostname = knownhost(hostname, hostip, ghosthandling);
	if (canonhostname) hostname = canonhostname;

	hosthandle = xtreeFind(rbhosts, hostname);
	if (hosthandle == xtreeEnd(rbhosts)) goto done;
	else hwalk = xtreeData(rbhosts, hosthandle);

	switch (cmd) {
	  case CMD_DROPTEST:
		testhandle = xtreeFind(rbtests, n1);
		if (testhandle == xtreeEnd(rbtests)) goto done;
		twalk = xtreeData(rbtests, testhandle);

		for (lwalk = hwalk->logs; (lwalk && (lwalk->test != twalk)); lwalk = lwalk->next) ;
		if (lwalk == NULL) goto done;
		if (lwalk == hwalk->pinglog) hwalk->pinglog = NULL;
		if (lwalk == hwalk->logs) {
			hwalk->logs = hwalk->logs->next;
		}
		else {
			xymond_log_t *plog;
			for (plog = hwalk->logs; (plog->next != lwalk); plog = plog->next) ;
			plog->next = lwalk->next;
		}
		free_log_t(lwalk);
		break;

	  case CMD_DROPHOST:
	  case CMD_DROPSTATE:
		/* Unlink the hostlist entry */
		xtreeDelete(rbhosts, hostname);
		hostcount--;

		/* Loop through the host logs and free them */
		lwalk = hwalk->logs;
		while (lwalk) {
			xymond_log_t *tmp = lwalk;
			lwalk = lwalk->next;

			free_log_t(tmp);
		}

		/* Free the hostlist entry */
		xfree(hwalk->hostname);
		while (hwalk->clientmsgs) {
			clientmsg_list_t *czombie = hwalk->clientmsgs;
			hwalk->clientmsgs = hwalk->clientmsgs->next;

			xfree(czombie->collectorid);
			xfree(czombie->msg);
			if (czombie->sections) xfree(czombie->sections);
			xfree(czombie);
		}
		xfree(hwalk);
		break;

	  case CMD_RENAMEHOST:
		hwalk->hostdatasaveexpires = 0;
		xtreeDelete(rbhosts, hostname);
		xfree(hwalk->hostname);
		hwalk->hostname = strdup(n1);
		xtreeAdd(rbhosts, hwalk->hostname, hwalk);
		break;

	  case CMD_RENAMETEST:
		testhandle = xtreeFind(rbtests, n1);
		if (testhandle == xtreeEnd(rbtests)) goto done;
		twalk = xtreeData(rbtests, testhandle);

		for (lwalk = hwalk->logs; (lwalk && (lwalk->test != twalk)); lwalk = lwalk->next) ;
		if (lwalk == NULL) goto done;

		if (lwalk == hwalk->pinglog) hwalk->pinglog = NULL;

		testhandle = xtreeFind(rbtests, n2);
		if (testhandle == xtreeEnd(rbtests)) {
			newt = create_testinfo(n2);
		}
		else {
			newt = xtreeData(rbtests, testhandle);
		}
		lwalk->test = newt;
		break;
	}

	/*
	 * Persist this mutation promptly: the main loop checkpoints only when
	 * "now > nextcheckpoint", so forcing it to 0 triggers a checkpoint next
	 * cycle instead of waiting up to checkpointinterval - closing the window
	 * where a restart would reload a stale checkpoint and resurrect the drop.
	 */
	nextcheckpoint = 0;

done:
	MEMUNDEFINE(hostip);

	dbgprintf("<- handle_dropnrename\n");

	return;
}


unsigned char *get_filecache(char *fn, long *len)
{
	xtreePos_t handle;
	filecache_t *item;
	unsigned char *result;

	handle = xtreeFind(rbfilecache, fn);
	if (handle == xtreeEnd(rbfilecache)) return NULL;

	item = (filecache_t *)xtreeData(rbfilecache, handle);
	if (item->len < 0) return NULL;

	result = (unsigned char *)malloc(item->len);
	memcpy(result, item->fdata, item->len);
	*len = item->len;

	return result;
}


void add_filecache(char *fn, unsigned char *buf, off_t buflen)
{
	xtreePos_t handle;
	filecache_t *newitem;

	handle = xtreeFind(rbfilecache, fn);
	if (handle == xtreeEnd(rbfilecache)) {
		newitem = (filecache_t *)malloc(sizeof(filecache_t));
		newitem->fn = strdup(fn);
		newitem->len = buflen;
		newitem->fdata = (unsigned char *)malloc(buflen);
		memcpy(newitem->fdata, buf, buflen);
		xtreeAdd(rbfilecache, newitem->fn, newitem);
	}
	else {
		newitem = (filecache_t *)xtreeData(rbfilecache, handle);
		if (newitem->fdata) xfree(newitem->fdata);
		newitem->len = buflen;
		newitem->fdata = (unsigned char *)malloc(buflen);
		memcpy(newitem->fdata, buf, buflen);
	}
}


void flush_filecache(void)
{
	xtreePos_t handle;

	for (handle = xtreeFirst(rbfilecache); (handle != xtreeEnd(rbfilecache)); handle = xtreeNext(rbfilecache, handle)) {
		filecache_t *item = (filecache_t *)xtreeData(rbfilecache, handle);
		if (item->fdata) xfree(item->fdata);
		item->len = -1;
	}
}


int get_config(char *fn, conn_t *msg)
{
	char fullfn[PATH_MAX];
	FILE *fd = NULL;
	size_t fnlen;
	static int allowallconfigs = -1;
	struct stat st;
	strbuffer_t *inbuf, *result;

	dbgprintf("-> get_config %s\n", fn);

	if (allowallconfigs == -1) allowallconfigs = (strcmp(xgetenv("ALLOWALLCONFIGFILES"), "TRUE") == 0);

	fnlen = strlen(fn);
	if (fnlen < 4) {
		errprintf("Config filename requested (%s) is too short\n", fn);
		return -1;
	}

	/* Make sure it ends in .cfg */
	if ((!allowallconfigs) && (strcasecmp(fn + fnlen - 4, ".cfg") != 0) ) {
		errprintf("Config filename requested (%s) doesn't end in '.cfg'\n", fn);
		return -1;
	}

	snprintf(fullfn, sizeof(fullfn), "%s/etc/%s", xgetenv("XYMONHOME"), fn);
	if (! (lstat(fullfn, &st) == 0) ) {
		errprintf("Config file %s (%s) error: %s\n", fn, fullfn, strerror(errno));
		return -1;
        }
	if (! S_ISREG(st.st_mode)) {
		errprintf("Config file requested (%s) is not a regular file\n", fullfn);
		return -1;
	}

	fd = stackfopen(fullfn, "r", NULL);
	if (fd == NULL) {
		errprintf("Config file %s not readable\n", fn);
		return -1;
	}

	inbuf = newstrbuffer(0);
	result = newstrbuffer(0);
	while (stackfgets(inbuf, NULL) != NULL) addtostrbuffer(result, inbuf);
	stackfclose(fd);
	freestrbuffer(inbuf);

	msg->buflen = STRBUFLEN(result);
	msg->buf = grabstrbuffer(result);
	msg->bufp = msg->buf + msg->buflen;

	dbgprintf("<- get_config\n");

	return 0;
}

int get_binary(char *fn, conn_t *msg)
{
	char fullfn[PATH_MAX];
	int fd;
	struct stat st;
	unsigned char *result;
	long flen;

	dbgprintf("-> get_binary %s\n", fn);
	snprintf(fullfn, sizeof(fullfn), "%s/download/%s", xgetenv("XYMONHOME"), fn);

	result = get_filecache(fullfn, &flen);
	if (!result) {
		fd = open(fullfn, O_RDONLY);
		if (fd == -1) {
			errprintf("Download file %s not found\n", fn);
			return -1;
		}

		if (fstat(fd, &st) == 0) {
			ssize_t n;

			result = (unsigned char *)malloc(st.st_size);
			n = read(fd, result, st.st_size);
			if (n != st.st_size) {
				errprintf("Error reading from %s : %s\n", fn, strerror(errno));
				xfree(result); result = NULL;
				close(fd);
				return -1;
			}

			flen = st.st_size;
			add_filecache(fullfn, result, flen);
			close(fd);
		}
		else {
			errprintf("Impossible - cannot fstat() an open file ..\n");
			close(fd);
			return -1;
		}
	}

	msg->buflen = flen;
	msg->buf = result;
	msg->bufp = msg->buf + msg->buflen;

	dbgprintf("<- get_binary\n");

	return 0;
}

char *timestr(time_t tstamp)
{
	static char *result[10] = { NULL, };
	static int residx = -1;
	char *p;

	if (tstamp < DISABLED_UNTIL_OK) {
		residx = -1;
	}
	else if (tstamp == DISABLED_UNTIL_OK) {
		return "Until OK";
	}
	else if (tstamp == 0) {
		return "N/A";
	}
	else {
		if (result[++residx] == NULL) result[residx] = (char *)malloc(30);
		strcpy(result[residx], ctime(&tstamp));
		p = strchr(result[residx], '\n'); if (p) *p = '\0';
	}

	return result[residx];
}


int parseinequality(char *str, unsigned int *flags)
{
	if (strncmp(str, ">=", 2) == 0) {
		*(flags) |= COMPARE_GE;
		return 2;
	}
	else if (strncmp(str, "<=", 2) == 0) {
		*(flags) |= COMPARE_LE;
		return 2;
	}
	else if (strncmp(str, "!=", 2) == 0) {
		*(flags) |= COMPARE_NE;
		return 2;
	}
	else if (strncmp(str, ">", 1) == 0) {
		*(flags) |= COMPARE_GT;
		return 1;
	}
	else if (strncmp(str, "<", 1) == 0) {
		*(flags) |= COMPARE_LT;
		return 1;
	}
	else if (strncmp(str, "=", 1) == 0) {
		*(flags) |= COMPARE_EQ;
		return 1;
	}
	else errprintf("Missing comparison operator: %s\n", str);
	return 0;
}

hostfilter_rec_t *setup_filter(char *buf, char **fields, int *acklevel, int *havehostfilter)
{
	char *tok;
	hostfilter_rec_t *filterhead = NULL, *filtertail = NULL;
	static pcre2_code *xmhptn = NULL;

	dbgprintf("-> setup_filter: %s\n", buf);

	if (!xmhptn) xmhptn = compileregex("^(XMH_.*)=(.*)");

	*fields = NULL;

	tok = strtok(buf, " \t\r\n");
	if (tok) tok = strtok(NULL, " \t\r\n");
	while (tok) {
		hostfilter_rec_t *newrec = NULL;
		char *xmhfld = NULL, *xmhval = NULL;

		/* Get filter */
		if ((strncmp(tok, "XMH_", 4) == 0)
			&& pickdata(tok, xmhptn, 1, /*nargs*/2, &xmhfld, &xmhval))
		{
			enum xmh_item_t fld = xmh_key_idx(xmhfld);

			if ((fld != XMH_LAST) && (*xmhfld) && (*xmhval)) {
				newrec = (hostfilter_rec_t *)calloc(1, sizeof(hostfilter_rec_t));
				newrec->filtertype = FILTER_XMH;
				newrec->field = fld;
				newrec->wantedptn = compileregex(xmhval);
			}
			xfree(xmhfld); xfree(xmhval);
		}
		else if ((strncmp(tok, "page=", 5) == 0) && (*(tok+5))) {
			newrec = (hostfilter_rec_t *)calloc(1, sizeof(hostfilter_rec_t));
			newrec->filtertype = FILTER_PAGEPATH;
			newrec->wantedptn = compileregex(tok+5);
		}
		else if ((strncmp(tok, "host=", 5) == 0) && (*(tok+5))) {
			newrec = (hostfilter_rec_t *)calloc(1, sizeof(hostfilter_rec_t));
			newrec->filtertype = FILTER_XMH;
			newrec->field = XMH_HOSTNAME;
			newrec->wantedptn = compileregex(tok+5);
			newrec->handle = xtreeFind(rbhosts, tok+5);
		}
		else if ((strncmp(tok, "net=", 4) == 0) && (*(tok+4))) {
			newrec = (hostfilter_rec_t *)calloc(1, sizeof(hostfilter_rec_t));
			newrec->filtertype = FILTER_XMH;
			newrec->field = XMH_NET;
			newrec->wantedptn = compileregex(tok+4);
		}
		else if ((strncmp(tok, "ip=", 3) == 0) && (*(tok+3))) {
			newrec = (hostfilter_rec_t *)calloc(1, sizeof(hostfilter_rec_t));
			newrec->filtertype = FILTER_XMH;
			newrec->field = XMH_IP;
			newrec->wantedptn = compileregex(tok+3);
		}
		else if ((strncmp(tok, "lastchange", 10) == 0) && (*(tok+10))) {
			int skipchar;
			newrec = (hostfilter_rec_t *)calloc(1, sizeof(hostfilter_rec_t));
			newrec->filtertype = FILTER_FIELDTIME;
			newrec->boardfield = F_LASTCHANGE;
			skipchar = parseinequality(tok+10, &newrec->flags);
			if (skipchar) newrec->wantedvalue = atoi(tok+skipchar+10);
			else xfree(newrec);
		}
		else if ((strncmp(tok, "logtime", 7) == 0) && (*(tok+7))) {
			int skipchar;
			newrec = (hostfilter_rec_t *)calloc(1, sizeof(hostfilter_rec_t));
			newrec->filtertype = FILTER_FIELDTIME;
			newrec->boardfield = F_LOGTIME;
			skipchar = parseinequality(tok+7, &newrec->flags);
			if (skipchar) newrec->wantedvalue = atoi(tok+skipchar+7);
			else xfree(newrec);
		}
		else if ((strncmp(tok, "validtime", 9) == 0) && (*(tok+9))) {
			int skipchar;
			newrec = (hostfilter_rec_t *)calloc(1, sizeof(hostfilter_rec_t));
			newrec->filtertype = FILTER_FIELDTIME;
			newrec->boardfield = F_VALIDTIME;
			skipchar = parseinequality(tok+9, &newrec->flags);
			if (skipchar) newrec->wantedvalue = atoi(tok+skipchar+9);
			else xfree(newrec);
		}
		else if ((strncmp(tok, "acktime", 7) == 0) && (*(tok+7))) {
			int skipchar;
			newrec = (hostfilter_rec_t *)calloc(1, sizeof(hostfilter_rec_t));
			newrec->filtertype = FILTER_FIELDTIME;
			newrec->boardfield = F_ACKTIME;
			skipchar = parseinequality(tok+7, &newrec->flags);
			if (skipchar) newrec->wantedvalue = atoi(tok+skipchar+7);
			else xfree(newrec);
		}
		else if ((strncmp(tok, "disabletime", 11) == 0) && (*(tok+11))) {
			int skipchar;
			newrec = (hostfilter_rec_t *)calloc(1, sizeof(hostfilter_rec_t));
			newrec->filtertype = FILTER_FIELDTIME;
			newrec->boardfield = F_DISABLETIME;
			skipchar = parseinequality(tok+11, &newrec->flags);
			if (skipchar) newrec->wantedvalue = atoi(tok+skipchar+11);
			else xfree(newrec);
		}
		else if ((strncmp(tok, "msg=", 4) == 0) && (*(tok+4))) {
			newrec = (hostfilter_rec_t *)calloc(1, sizeof(hostfilter_rec_t));
			newrec->filtertype = FILTER_FIELD;
			newrec->boardfield = F_MSG;
			newrec->wantedptn = compileregex(tok+4);
		}
		else if ((strncmp(tok, "ackmsg=", 7) == 0) && (*(tok+7))) {
			newrec = (hostfilter_rec_t *)calloc(1, sizeof(hostfilter_rec_t));
			newrec->filtertype = FILTER_FIELD;
			newrec->boardfield = F_ACKMSG;
			newrec->wantedptn = compileregex(tok+7);
		}
		else if ((strncmp(tok, "dismsg=", 7) == 0) && (*(tok+7))) {
			newrec = (hostfilter_rec_t *)calloc(1, sizeof(hostfilter_rec_t));
			newrec->filtertype = FILTER_FIELD;
			newrec->boardfield = F_DISMSG;
			newrec->wantedptn = compileregex(tok+7);
		}
		else if ((strncmp(tok, "test=", 5) == 0) && (*(tok+5))) {
			newrec = (hostfilter_rec_t *)calloc(1, sizeof(hostfilter_rec_t));
			newrec->filtertype = FILTER_TEST;
			newrec->wantedptn = compileregex(tok+5);
			newrec->handle = xtreeFind(rbtests, tok+5);
		}
		else if ((strncmp(tok, "tag=", 4) == 0) && (*(tok+4))) {
			newrec = (hostfilter_rec_t *)calloc(1, sizeof(hostfilter_rec_t));
			newrec->filtertype = FILTER_TAG;
			newrec->wantedptn = compileregex(tok+4);
			newrec->handle = xtreeFind(rbtests, tok+4);
		}
		else if ((strncmp(tok, "color=", 6) == 0) && (*(tok+6))) {
			char *col, *tokptr = NULL;

			newrec = (hostfilter_rec_t *)calloc(1, sizeof(hostfilter_rec_t));
			newrec->filtertype = FILTER_COLOR;
			col = strtok_r(tok+6, ",", &tokptr);
			while (col) {
				newrec->wantedvalue |= (1 << parse_color(col));
				col = strtok_r(NULL, ",", &tokptr);
			}
		}
		else if ((strncmp(tok, "acklevel=", 9) == 0) && (*(tok+9))) {
			newrec = (hostfilter_rec_t *)calloc(1, sizeof(hostfilter_rec_t));
			newrec->filtertype = FILTER_ACKLEVEL;
			newrec->wantedvalue = atoi(tok+9);
			if (*acklevel) *acklevel = newrec->wantedvalue;
		}
		else if (strncmp(tok, "notdown", 7) == 0) {
			newrec = (hostfilter_rec_t *)calloc(1, sizeof(hostfilter_rec_t));
			newrec->filtertype = FILTER_NOTDOWN;
			if ((*(tok+7) == '=') && (*(tok+8))) {
				newrec->wantedptn = compileregex(tok+8);
			}
			else {
				char *ptn = (char *)malloc(strlen(xgetenv("PINGCOLUMN")) + 3);
				sprintf(ptn, "^%s$", xgetenv("PINGCOLUMN"));
				newrec->wantedptn = compileregex(ptn);
				xfree(ptn);
			}
		}
		else if (strncmp(tok, "down", 4) == 0) {
			newrec = (hostfilter_rec_t *)calloc(1, sizeof(hostfilter_rec_t));
			newrec->filtertype = FILTER_DOWN;
			if ((*(tok+4) == '=') && (*(tok+5))) {
				newrec->wantedptn = compileregex(tok+5);
			}
			else {
				char *ptn = (char *)malloc(strlen(xgetenv("PINGCOLUMN")) + 3);
				sprintf(ptn, "^%s$", xgetenv("PINGCOLUMN"));
				newrec->wantedptn = compileregex(ptn);
				xfree(ptn);
			}
		}
		else if (strncmp(tok, "fields=", 7) == 0) {
			*fields = tok+7;
		}
		else {
			/* Might be an old-style HOST.TEST request */
			char *hname, *tname, hostip[IP_ADDR_STRLEN];

			MEMDEFINE(hostip);

			hname = tok;
			tname = strrchr(tok, '.');
			if (tname) { *tname = '\0'; tname++; }
			uncommafy(hname);
			hname = knownhost(hname, hostip, ghosthandling);

			if (hname && tname) {
				newrec = (hostfilter_rec_t *)calloc(1, sizeof(hostfilter_rec_t));
				newrec->filtertype = FILTER_XMH;
				newrec->field = XMH_HOSTNAME;
				newrec->wantedptn = compileregex(hname);
				newrec->handle = xtreeFind(rbhosts, hname);

				newrec->next = (hostfilter_rec_t *)calloc(1, sizeof(hostfilter_rec_t));
				newrec->next->filtertype = FILTER_TEST;
				newrec->next->wantedptn = compileregex(tname);
				newrec->next->handle = xtreeFind(rbtests, tname);
			}
		}

		if (newrec) {
			if (filtertail) {
				filtertail->next = newrec; 
			}
			else {
				filterhead = filtertail = newrec;
			}
			while (filtertail->next) filtertail = filtertail->next;
		}

		tok = strtok(NULL, " \t\r\n");
	}

	if (havehostfilter) {
		hostfilter_rec_t *fwalk = filterhead;
	
		*havehostfilter = 0;
		while (fwalk && !(*havehostfilter)) { 
			*havehostfilter = ((fwalk->filtertype == FILTER_XMH) && (fwalk->field == XMH_HOSTNAME)); 
			fwalk = fwalk->next;
		}
	}

	dbgprintf("<- setup_filter: %s\n", buf);

	return filterhead;
}



boardfield_t *setup_fields(char *fieldstr)
{
	char *s, *tok;
	int tsize = 0;
	boardfield_t *boardfields = NULL;

	boardfields = (boardfield_t *)calloc(++tsize, sizeof(boardfield_t));

	s = strdup(fieldstr);
	tok = strtok(s, ",");
	while (tok) {
		enum boardfield_t fieldid = F_LAST;
		enum xmh_item_t xmhfieldid = XMH_LAST;
		int validfield = 1;

		if (strncmp(tok, "BBH_", 4) == 0) memmove(tok, "XMH_", 4);	/* For compatibility */

		if (strncmp(tok, "XMH_", 4) == 0) {
			fieldid = F_HOSTINFO;
			xmhfieldid = xmh_key_idx(tok);
			validfield = (xmhfieldid != XMH_LAST);
		}
		else {
			int i;
			for (i=0; (boardfieldnames[i].name && strcmp(tok, boardfieldnames[i].name)); i++) ;
			if (boardfieldnames[i].name) {
				fieldid = boardfieldnames[i].id;
				xmhfieldid = XMH_LAST;
			}
		}

		if ((fieldid != F_LAST) && validfield) {
			boardfields[tsize-1].field = fieldid;
			boardfields[tsize-1].xmhfield = xmhfieldid;
			boardfields = (boardfield_t *)realloc(boardfields, (++tsize)*sizeof(boardfield_t));
		}

		tok = strtok(NULL, ",");
	}

	boardfields[tsize-1].field = F_NONE;
	boardfields[tsize-1].xmhfield = XMH_LAST;

	xfree(s);
	return boardfields;
}


void clear_filter(hostfilter_rec_t *filter)
{
	hostfilter_rec_t *fwalk, *zombie;

	fwalk = filter;
	while (fwalk) {
		zombie = fwalk; fwalk = fwalk->next;

		if (zombie->wantedptn) freeregex(zombie->wantedptn);
		xfree(zombie);
	}
}


int match_host_filter(void *hinfo, hostfilter_rec_t *filter, int matchontests, char ***tags)
{
	int matched = 1, downcount, matchcount;
	hostfilter_rec_t *fwalk;
	char *val;
	xtreePos_t hosthandle;
	xymond_hostlist_t *hwalk;
	xymond_log_t *lwalk;
	char **taglist = NULL;
	int taglistsz = 0;

	if (tags) *tags = NULL;

	if (!filter) return 1;	/* Empty filter matches all */
	fwalk = filter;
	while (fwalk && matched) {
		switch (fwalk->filtertype) {
		  case FILTER_XMH:
			val = xmh_item(hinfo, fwalk->field);
			matched = (val ? matchregex(val, fwalk->wantedptn) : 0);
			break;

		  case FILTER_PAGEPATH:
			matched = 0;
			val = xmh_item_multi(hinfo, XMH_PAGEPATH);
			while (val && !matched) {
				matched = matchregex(pagepath_matchname(val), fwalk->wantedptn);
				val = xmh_item_multi(NULL, XMH_PAGEPATH);
			}
			break;

		  case FILTER_TAG:
			if (!matchontests) break;	/* When processing a xymondboard, we don't want to return entries that have a test in hosts.cfg but no test result */
			matched = 0;
			val = xmh_item_walk(hinfo);
			while (val) {
				if (matchregex(val, fwalk->wantedptn)) {
					matched = 1;

					if (tags) {
						taglistsz++;
						taglist = (char **)realloc(taglist, (taglistsz+1)*sizeof(char *));

						taglist[taglistsz-1] = val;
						taglist[taglistsz] = NULL;
					}
				}
				val = xmh_item_walk(NULL);
			}
			break;

		  case FILTER_DOWN:
			/* Want only hosts that are down */
			hosthandle = xtreeFind(rbhosts, xmh_item(hinfo, XMH_HOSTNAME));
			hwalk = xtreeData(rbhosts, hosthandle);
			if (!hwalk) continue;
			for (lwalk = hwalk->logs, downcount = 0, matchcount = 0; (lwalk); lwalk = lwalk->next) {
				if (matchregex(lwalk->test->name, fwalk->wantedptn)) {
					matchcount++;
					if (lwalk->color == COL_RED) {
						downcount++;
						if (tags) {
							taglistsz++;
							taglist = (char **)realloc(taglist, (taglistsz+1)*sizeof(char *));

							taglist[taglistsz-1] = lwalk->test->name;
							taglist[taglistsz] = NULL;
						}
					}
				}
			}
			if ((matchcount <= 0) || (downcount < matchcount)) matched = 0;
			break;

		  case FILTER_NOTDOWN:
			/* Dont want hosts where a service is down. Any test matching the pattern and is red will trigger this host not being matched */
			hosthandle = xtreeFind(rbhosts, xmh_item(hinfo, XMH_HOSTNAME));
			hwalk = xtreeData(rbhosts, hosthandle);
			if (!hwalk) continue;
			for (lwalk = hwalk->logs, downcount = 0, matchcount = 0; (lwalk); lwalk = lwalk->next) {
				if (matchregex(lwalk->test->name, fwalk->wantedptn)) {
					matchcount++;
					if (lwalk->color == COL_RED) {
						downcount++;
						if (tags) {
							taglistsz++;
							taglist = (char **)realloc(taglist, (taglistsz+1)*sizeof(char *));

							taglist[taglistsz-1] = lwalk->test->name;
							taglist[taglistsz] = NULL;
						}
					}
				}
			}
			if (downcount > 0) matched = 0;
			break;

		  default:
			break;
		}

		fwalk = fwalk->next;
	}

	if (taglist && tags) *tags = taglist;
	return matched;
}

int match_test_filter(xymond_log_t *log, hostfilter_rec_t *filter)
{
	char *testedstr;
	int testedval;
	int matched = 1;
	hostfilter_rec_t *fwalk;

	if (!filter) return 1;	/* Empty filter matches all */
	fwalk = filter;
	while (fwalk && matched) {
		switch (fwalk->filtertype) {
		  case FILTER_TEST:
			matched = matchregex(log->test->name, fwalk->wantedptn);
			break;

		  case FILTER_COLOR:
			matched = ( ((1 << log->color) & fwalk->wantedvalue) != 0);
			break;

		  case FILTER_NOTDOWN:
			matched = (log->color != COL_RED);
			break;

		  case FILTER_DOWN:
			matched = (log->color == COL_RED);
			break;

		  case FILTER_FIELDTIME:
			switch (fwalk->boardfield) {
			  case F_LASTCHANGE: testedval = log->lastchange; break;
			  case F_LOGTIME: testedval = log->logtime; break;
			  case F_VALIDTIME: testedval = log->validtime; break;
			  case F_ACKTIME: testedval = log->acktime; break;
			  case F_DISABLETIME: testedval = log->enabletime; break;
			  default: errprintf("Unknown FILTER_FIELDTIME field given\n"); testedval = -2; break;
			}
			matched = (testedval != -2) ? 
				( 	((fwalk->flags & COMPARE_GT) && (testedval >  fwalk->wantedvalue)) ||
					((fwalk->flags & COMPARE_GE) && (testedval >= fwalk->wantedvalue)) ||
					((fwalk->flags & COMPARE_LT) && (testedval <  fwalk->wantedvalue)) ||
					((fwalk->flags & COMPARE_LE) && (testedval <= fwalk->wantedvalue)) ||
					((fwalk->flags & COMPARE_EQ) && (testedval == fwalk->wantedvalue)) ||
					((fwalk->flags & COMPARE_NE) && (testedval != fwalk->wantedvalue)) ) : 0;
			break;

		  case FILTER_FIELD:
			switch (fwalk->boardfield) {
			  case F_MSG: testedstr = log->message; break;
			  case F_ACKMSG: testedstr = log->ackmsg; break;
			  case F_DISMSG: testedstr = log->dismsg; break;
			  default: errprintf("Unknown FILTER_FIELD field given\n"); testedstr = NULL; break;
			}
			matched = (testedstr ? matchregex(testedstr, fwalk->wantedptn) : 0 );
			break;

		  default:
			break;
		}

		fwalk = fwalk->next;
	}

	return matched;
}


strbuffer_t *generate_outbuf(strbuffer_t **prebuf, boardfield_t *boardfields, xymond_hostlist_t *hwalk, xymond_log_t *lwalk, int acklevel)
{
	int f_idx;
	enum boardfield_t f_type;
	strbuffer_t *buf;
	char *eoln;
	void *hinfo = NULL;
	char *acklist = NULL;
	modifier_t *mwalk;
	time_t timeroffset = (getcurrenttime(NULL) - gettimer());
	char l[1024];

	buf = (prebuf ? *prebuf : newstrbuffer(0));

	/* Now generate the data */
	for (f_idx = 0, f_type = boardfields[0].field; ((f_type != F_NONE) && (f_type != F_LAST)); f_type = boardfields[++f_idx].field) {
		if ((lwalk == NULL) && (f_type != F_HOSTINFO)) continue;
		if (f_idx > 0) addtobuffer(buf, "|");

		switch (f_type) {
		  case F_NONE: break;
		  case F_IP: snprintf(l, sizeof(l), "%s", hwalk->ip); addtobuffer(buf, l); break;
		  case F_HOSTNAME: addtobuffer(buf, hwalk->hostname); break;
		  case F_TESTNAME: addtobuffer(buf, lwalk->test->name); break;
		  case F_COLOR: addtobuffer(buf, colnames[lwalk->color]); break;
		  case F_PREVREPORTCOLOR: addtobuffer(buf, colnames[lwalk->oldcolor]); break;
		  case F_PREVCHANGECOLOR: addtobuffer(buf, colnames[lwalk->prevchangecolor]); break;
		  case F_PREVGAPCOLOR: addtobuffer(buf, colnames[lwalk->gapreportedcolor]); break;
		  case F_FLAGS: if (lwalk->testflags) addtobuffer(buf, lwalk->testflags); break;
		  case F_LASTCHANGE: snprintf(l, sizeof(l), "%d", (int)lwalk->lastchange); addtobuffer(buf, l); break;
		  case F_LOGTIME: snprintf(l, sizeof(l), "%d", (int)lwalk->logtime); addtobuffer(buf, l); break;
		  case F_VALIDTIME: snprintf(l, sizeof(l), "%d", (int)lwalk->validtime); addtobuffer(buf, l); break;
		  case F_ACKTIME: snprintf(l, sizeof(l), "%d", (int)lwalk->acktime); addtobuffer(buf, l); break;
		  case F_DISABLETIME: snprintf(l, sizeof(l), "%d", (int)lwalk->enabletime); addtobuffer(buf, l); break;
		  case F_SENDER: addtobuffer(buf, lwalk->sender); break;
		  case F_TRANSPORT: addtobuffer(buf, lwalk->transport); break;
		  case F_COOKIE: if (lwalk->cookie) addtobuffer(buf, lwalk->cookie); break;

		  case F_LINE1:
			eoln = strchr(lwalk->message, '\n'); if (eoln) *eoln = '\0';
			addtobuffer(buf, msg_data(lwalk->message, 0));
			if (eoln) *eoln = '\n';
			break;

		  case F_ACKMSG: if (lwalk->ackmsg) addtobuffer(buf, nlencode(lwalk->ackmsg)); break;
		  case F_DISMSG: if (lwalk->dismsg) addtobuffer(buf, nlencode(lwalk->dismsg)); break;
		  case F_MSG: addtobuffer(buf, nlencode(lwalk->message)); break;
		  case F_CLIENT: addtobuffer(buf, (hwalk->clientmsgs ? "Y" : "N")); break;
		  case F_CLIENTTSTAMP: snprintf(l, sizeof(l), "%ld", (hwalk->clientmsgs ? (long) (hwalk->clientmsgtstamp + timeroffset) : 0)); addtobuffer(buf, l); break;

		  case F_ACKLIST: 
			flush_acklist(lwalk, 0);
			acklist = acklist_string(lwalk, acklevel);
		        if (acklist) addtobuffer(buf, nlencode(acklist));
			break;

		  case F_HOSTINFO:
			hinfo = hostinfo(hwalk->hostname);
			if (hinfo) {
				char *infostr = xmh_item(hinfo, boardfields[f_idx].xmhfield);
				if (infostr) addtobuffer(buf, infostr);
			}
			break;

		  case F_FLAPINFO:
			/*
			 * xymon.1 defines these as the latest and the first status
			 * change: both ends of the flap ring. lastchange is neither
			 * any more, and using it could invert the pair. Cast rather
			 * than assume time_t is long, or the two %s shift.
			 */
			snprintf(l, sizeof(l), "%d/%ld/%ld/%s/%s",
				 lwalk->flapping,
				 (long)((flapcount > 0) ? lwalk->flapchange[0] : 0),
				 (long)((flapcount > 0) ? lwalk->flapchange[flapcount-1] : 0),
				 colnames[lwalk->oldflapcolor], colnames[lwalk->currflapcolor]);
			addtobuffer(buf, l);
			break;

		  case F_STATS:
			snprintf(l, sizeof(l), "statuschanges=%lu", lwalk->statuschangecount);
			addtobuffer(buf, l);
			break;

		  case F_MODIFIERS:
			for (mwalk = lwalk->modifiers; (mwalk); mwalk = mwalk->next) {
				if (mwalk->valid <= 0) continue;
				addtobuffer(buf, nlencode(mwalk->cause));
			}
			break;

		  case F_MATCHEDTAG: break;
		  case F_LAST: break;
		}
	}
	addtobuffer(buf, "\n");

	return buf;
}


strbuffer_t *generate_hostinfo_outbuf(strbuffer_t **prebuf, boardfield_t *boardfields, void *hinfo, char **tags)
{
	int f_idx, tagi;
	strbuffer_t *buf;
	char l[1024];
	char *infostr = NULL;

	buf = (prebuf ? *prebuf : newstrbuffer(0));

	for (f_idx = 0; (boardfields[f_idx].field != F_NONE); f_idx++) {
		if (f_idx > 0) addtobuffer(buf, "|");

		switch (boardfields[f_idx].field) {
		  case F_HOSTINFO:
			infostr = xmh_item(hinfo, boardfields[f_idx].xmhfield);
			if (infostr) {
				if (boardfields[f_idx].xmhfield != XMH_RAW) infostr = nlencode(infostr);
				addtobuffer(buf, infostr);
			}
			break;

		  case F_MATCHEDTAG:
			if (tags) {
				tagi = 0;
				while (tags[tagi]) {
					if (tagi > 0) 
						addtobuffer_many(buf, "|", tags[tagi++], NULL);
					else
						addtobuffer(buf, tags[tagi++]);
				}
			}
			break;

		  default: break;
		}
	}

	addtobuffer(buf, "\n");
	return buf;
}


/*
 * Make room in a connection's input buffer for the next read. Returns 0 when
 * the sender went past MAX_XYMON_INBUFSZ: the connection is then closed.
 */
static int inbuf_room(conn_t *c)
{
	char *eoln;
	char cwtext[IP_ADDR_STRLEN];

	if ((c->bufsz - c->buflen) >= 2048) return 1;

	if (c->bufsz < MAX_XYMON_INBUFSZ) {
		c->bufsz += XYMON_INBUF_INCREMENT;
		c->buf = (unsigned char *) realloc(c->buf, c->bufsz);
		c->bufp = c->buf + c->buflen;
		return 1;
	}

	/* Someone is flooding us */
	*(c->buf + 200) = '\0';
	eoln = strchr(c->buf, '\n');
	if (eoln) *eoln = '\0';
	errprintf("Data flooding from %s - 1st line %s\n",
		  sockaddr_text((struct sockaddr *)&c->addr, cwtext, sizeof(cwtext)), c->buf);
	shutdown(c->sock, SHUT_RDWR);
	close(c->sock);
	c->sock = -1;
	c->doingwhat = NOTALK;
	return 0;
}

/*
 * TLS on the --tls-listen ports: the same conversation as in plaintext, with
 * close_notify where plaintext has the half-close -- the client's ends its
 * message, ours ends the response. A connection that ends without one did
 * not deliver a whole message and is dropped.
 */
#ifdef HAVE_OPENSSL
#include <openssl/err.h>
#include <openssl/x509.h>

#if OPENSSL_VERSION_NUMBER < 0x10100000L
#define X509_get0_notBefore X509_get_notBefore
#define X509_get0_notAfter X509_get_notAfter
#endif

static SSL_CTX *tlsctx = NULL;

/* Whole days the certificate in ctx has left; -1 when it has expired, -2 when it is not valid yet */
static int tls_days_left(SSL_CTX *ctx)
{
	X509 *x = SSL_CTX_get0_certificate(ctx);
	int days, secs;

	/* ASN1_TIME_diff() for both ends: X509_cmp_current_time() is deprecated
	   in OpenSSL 4.0. A diff that cannot be made leaves the certificate to
	   the notAfter check, as X509_cmp_current_time()'s 0 did. */
	if (ASN1_TIME_diff(&days, &secs, NULL, X509_get0_notBefore(x)) && ((days > 0) || ((days == 0) && (secs > 0)))) return -2;
	if (!ASN1_TIME_diff(&days, &secs, NULL, X509_get0_notAfter(x)) || (days < 0) || ((days == 0) && (secs <= 0))) return -1;
	return days;
}

/* The server context, from XYMOND_TLS_CERT, XYMOND_TLS_KEY, XYMOND_TLS_CA and XYMOND_TLS_REQUIRE_CERT */
static SSL_CTX *tls_load(void)
{
	char err[512];
	char *cert = xgetenv("XYMOND_TLS_CERT"), *key = xgetenv("XYMOND_TLS_KEY"), *ca = xgetenv("XYMOND_TLS_CA");
	char *require = xgetenv("XYMOND_TLS_REQUIRE_CERT");
	SSL_CTX *ctx;

	/* Not read as FALSE when misspelt: that would quietly serve clients it was set to refuse */
	if ((strcmp(require, "TRUE") != 0) && (strcmp(require, "FALSE") != 0)) {
		errprintf("TLS: XYMOND_TLS_REQUIRE_CERT is \"%s\", not TRUE or FALSE\n", require);
		return NULL;
	}

	/* With a CA, clients are asked for a certificate, which then must verify; one without
	   is still served, unless XYMOND_TLS_REQUIRE_CERT -- which needs the CA */
	ctx = xymontls_server_ctx(cert, ((key && *key) ? key : NULL), ((ca && *ca) ? ca : NULL),
				  (strcmp(require, "TRUE") == 0), err, sizeof(err));
	if (!ctx) {
		errprintf("TLS: %s\n", err);
		return NULL;
	}

	/* Served all the same: refusing to start would stop the plaintext port
	   too, for a certificate only the TLS clients need */
	switch (tls_days_left(ctx)) {
	  case -1: errprintf("TLS: WARNING: %s has expired; clients that verify it will refuse it\n", cert); break;
	  case -2: errprintf("TLS: WARNING: %s is not valid yet; clients that verify it will refuse it\n", cert); break;
	}
	return ctx;
}

/*
 * Log the TLS settings in effect. SIGHUP reloads the certificate and key files
 * but not the XYMOND_TLS_ settings -- tls_load() reads them with xgetenv(),
 * which keeps the startup environment -- so logging them on each load and
 * reload shows an operator what is actually in force, and makes a reload that
 * did not change a setting visible rather than silent.
 */
static void tls_log_settings(const char *action)
{
	char *ca = xgetenv("XYMOND_TLS_CA");

	errprintf("TLS: %s %s; CA %s; client certificates %s\n",
		  action, xgetenv("XYMOND_TLS_CERT"), (*ca ? ca : "none"),
		  (*ca == '\0') ? "not asked for" :
		  ((strcmp(xgetenv("XYMOND_TLS_REQUIRE_CERT"), "TRUE") == 0) ? "required" : "accepted"));
}

/* On SIGHUP: a renewed certificate replaces the old one; a broken one does not */
static void tls_reload(void)
{
	SSL_CTX *ctx;

	if (!tlsctx) return;
	ctx = tls_load();
	if (!ctx) {
		errprintf("TLS: keeping the TLS settings loaded before\n");
		return;
	}
	SSL_CTX_free(tlsctx);	/* sessions in progress hold their own reference */
	tlsctx = ctx;
	tls_log_settings("reloaded");
}

/*
 * --check-tls: load what --tls-listen would, as startup and SIGHUP do, and
 * say whether it would be served. A certificate outside its validity
 * period, which startup serves with a warning, fails here: no client that
 * verifies it would accept it.
 */
static int check_tls(void)
{
	SSL_CTX *ctx = tls_load();
	int days;

	if (!ctx) return 1;
	days = tls_days_left(ctx);
	if (days < 0) return 1;		/* tls_load() said why */

	errprintf("TLS: %s loads with its key and expires in %d days; client certificates %s\n",
		  xgetenv("XYMOND_TLS_CERT"), days,
		  (*xgetenv("XYMOND_TLS_CA") == '\0') ? "are not asked for" :
		  ((strcmp(xgetenv("XYMOND_TLS_REQUIRE_CERT"), "TRUE") == 0) ? "are required" : "are asked for"));
	SSL_CTX_free(ctx);
	return 0;
}

static int tls_start(conn_t *c)
{
	c->sslwant = 0;
	c->ssl = SSL_new(tlsctx);
	if (!c->ssl) return 0;
	SSL_set_fd(c->ssl, c->sock);
	SSL_set_accept_state(c->ssl);	/* the handshake runs within the first reads */
	return 1;
}

static int tls_wants(conn_t *c, int want)
{
	return (c->ssl && (c->sslwant == want));
}

/* The reason a TLS read or write failed, logged with the peer's address */
static void tls_failed(conn_t *c, char *what, int err)
{
	char cwtext[IP_ADDR_STRLEN];
	char reason[256];
	unsigned long e = ERR_get_error();

	if (e) ERR_error_string_n(e, reason, sizeof(reason));
	else if (err == SSL_ERROR_SYSCALL) snprintf(reason, sizeof(reason), "the connection ended without close_notify");
	else snprintf(reason, sizeof(reason), "TLS error %d", err);
	ERR_clear_error();
	errprintf("TLS %s from %s failed: %s\n", what,
		  sockaddr_text((struct sockaddr *)&c->addr, cwtext, sizeof(cwtext)), reason);
}

/*
 * One read, as in plaintext: TLS takes one record at a time off the socket,
 * so what is left of the message, and its close_notify, still wakes poll().
 * Returns 1 when the client's close_notify ended the message, 0 to wait for
 * more, -1 when the connection was dropped.
 */
static int tls_receive(conn_t *c)
{
	int n, err, up;

	/* Taken before the read: a failure resets it */
	up = SSL_is_init_finished(c->ssl);
	n = SSL_read(c->ssl, c->bufp, (c->bufsz - c->buflen - 1));
	c->sslwant = 0;
	if (n > 0) {
		c->bufp += n;
		c->buflen += n;
		*(c->bufp) = '\0';
		return (inbuf_room(c) ? 0 : -1);
	}

	err = SSL_get_error(c->ssl, n);
	if ((err == SSL_ERROR_WANT_READ) || (err == SSL_ERROR_WANT_WRITE)) {
		c->sslwant = ((err == SSL_ERROR_WANT_WRITE) ? TLSWANT_WRITE : TLSWANT_READ);
		return 0;
	}
	if (err == SSL_ERROR_ZERO_RETURN) return 1;

	tls_failed(c, (up ? "message" : "handshake"), err);
	shutdown(c->sock, SHUT_RDWR);
	close(c->sock);
	c->sock = -1;
	c->doingwhat = NOTALK;
	return -1;
}

/* Send what is left of the response; 1 when it is all sent, or cannot be */
static int tls_respond(conn_t *c)
{
	int n, err;

	c->sslwant = 0;
	while (c->buflen > 0) {
		n = SSL_write(c->ssl, c->bufp, c->buflen);
		if (n > 0) {
			c->bufp += n;
			c->buflen -= n;
			continue;
		}
		err = SSL_get_error(c->ssl, n);
		if ((err == SSL_ERROR_WANT_READ) || (err == SSL_ERROR_WANT_WRITE)) {
			c->sslwant = ((err == SSL_ERROR_WANT_WRITE) ? TLSWANT_WRITE : TLSWANT_READ);
			return 0;
		}
		tls_failed(c, "response", err);
		return 1;
	}
	return 1;
}

/* close_notify, best effort: the socket is closed right after */
static void tls_close(conn_t *c)
{
	if (c->ssl && SSL_is_init_finished(c->ssl)) SSL_shutdown(c->ssl);
	ERR_clear_error();
}

static void tls_free(conn_t *c)
{
	if (c->ssl) SSL_free(c->ssl);
	c->ssl = NULL;
}
#else
static int check_tls(void)
{
	errprintf("--check-tls: this xymond was built without OpenSSL\n");
	return 1;
}
static void tls_reload(void) { }
static int tls_wants(conn_t *c, int want) { return 0; }
static void tls_close(conn_t *c) { }
static void tls_free(conn_t *c) { }
#endif

void do_message(conn_t *msg, char *origin)
{
	static int nesting = 0;
	xymond_hostlist_t *h;
	testinfo_t *t;
	xymond_log_t *log;
	int color;
	char *downcause;
	char sender[IP_ADDR_STRLEN];
	char knownip[IP_ADDR_STRLEN];	/* the reported host's hosts.cfg address */
	char *knownname;		/* ... and its hosts.cfg name */
	char *grouplist;
	time_t now, timeroffset;
	char *msgfrom;

	nesting++;
	if (debug) {
		char *eoln = strchr(msg->buf, '\n');

		if (eoln) *eoln = '\0';
		dbgprintf("-> do_message/%d (%d bytes): %s\n", nesting, msg->buflen, msg->buf);
		if (eoln) *eoln = '\n';
	}

	MEMDEFINE(sender);

	/* Most likely, we will not send a response */
	msg->doingwhat = NOTALK;
	sockaddr_text((struct sockaddr *)&msg->addr, sender, sizeof(sender));
	now = getcurrenttime(NULL);
	timeroffset = (getcurrenttime(NULL) - gettimer());

	/* Save sender statistics */
	{
		xtreePos_t handle;
		senderstats_t *rec;

		handle = xtreeFind(rbsenders, sender);
		if (handle == xtreeEnd(rbsenders)) {
			rec = (senderstats_t *)malloc(sizeof(senderstats_t));
			rec->senderip = strdup(sender);
			rec->msgcount = 0;
			xtreeAdd(rbsenders, rec->senderip, rec);
		}
		else {
			rec = (senderstats_t *)xtreeData(rbsenders, handle);
		}

		rec->msgcount++;
	}

	if (traceall || tracelist) {
		int found = 0;

		if (traceall) {
			found = 1;
		}
		else {
			found = sender_in_list(tracelist, (struct sockaddr *)&msg->addr);
		}

		if (found) {
			char tracefn[PATH_MAX];
			struct timeval tv;
			struct timezone tz;
			FILE *fd;

			gettimeofday(&tv, &tz);

			snprintf(tracefn, sizeof(tracefn), "%s/%d_%06d_%s.trace", xgetenv("XYMONTMP"), 
				(int) tv.tv_sec, (int) tv.tv_usec, sender);
			fd = fopen(tracefn, "w");
			if (fd) {
				fwrite(msg->buf, msg->buflen, 1, fd);
				fclose(fd);
			}

			if (ignoretraced) goto done;
		}
	}

	/* Count statistics */
	update_statistics(msg->buf);

	if (strncmp(msg->buf, "extcombo ", 9) == 0) {
		char *ofsline, *origbuf, *p, *ofsstr, *tokr = NULL;
		int startofs, endofs;

		origbuf = ofsline = msg->buf;
		p = strchr(ofsline, '\n');
		if (p) 
			*p = '\0';
		else {
			/* Abort */
			goto done;
		}

		ofsstr = strtok_r(ofsline+9, " ", &tokr);
		startofs = atoi(ofsstr);
		if ((startofs <= 0) || (startofs >= msg->bufsz)) {
			/* Invalid offsets, abort */
			errprintf("Invalid start-offset in extcombo: startofs=%d, bufsz=%d\n", startofs, msg->bufsz);
			goto done;
		}

		do {
			char savechar;

			ofsstr = strtok_r(NULL, " ", &tokr);
			if (!ofsstr) continue;

			endofs = atoi(ofsstr);
			if ((endofs <= 0) || (endofs <= startofs) || (endofs > msg->bufsz)) {
				/* Invalid offsets, abort */
				errprintf("Invalid end-offset in extcombo: endofs=%d, bufsz=%d\n", endofs, msg->bufsz);
				msg->buf = origbuf;
				goto done;
			}

			msg->buf = origbuf + startofs;
			msg->buflen = (endofs - startofs);
			savechar = *(msg->buf + msg->buflen);
			*(msg->buf + msg->buflen) = '\0';

			do_message(msg, origin);
			*(msg->buf + msg->buflen) = savechar;
			startofs = endofs;
		} while (ofsstr);

		msg->buf = origbuf;
	}
	else if (strncmp(msg->buf, "combo\n", 6) == 0) {
		char *currmsg, *nextmsg;

		currmsg = msg->buf+6;
		do {
			int validsender = 1;

			nextmsg = strstr(currmsg, "\n\nstatus");
			if (nextmsg) { *(nextmsg+1) = '\0'; nextmsg += 2; }

			/* Pick out the real sender of this message */
			msgfrom = strstr(currmsg, "\nStatus message received from ");
			if (msgfrom) {
				sscanf(msgfrom, "\nStatus message received from %45s\n", sender);
				*msgfrom = '\0';
			}

			if (statussenders) {
				*knownip = '\0';
				get_hts_ip(currmsg, sender, origin, &h, &t, &grouplist, &log, &color, &downcause, NULL, 0, 0, knownip, &knownname);
				if (!oksender_host(statussenders, (*knownip ? knownip : NULL), knownname, msg, currmsg)) validsender = 0;
			}

			if (validsender) {
				get_hts(currmsg, sender, origin, &h, &t, &grouplist, &log, &color, &downcause, NULL, 1, 1);
				if (h && dbgfd && dbghost && (strcasecmp(h->hostname, dbghost) == 0)) {
					fprintf(dbgfd, "\n---- combo message from %s ----\n%s---- end message ----\n", sender, currmsg);
					fflush(dbgfd);
				}

				switch (color) {
				  case COL_PURPLE:
					errprintf("Ignored PURPLE status update from %s for %s.%s\n",
						  sender, (h ? h->hostname : "<unknown>"), (t ? t->name : "unknown"));
					break;

				  case COL_CLIENT:
					/* Pseudo color, allows us to send "client" data from a standard BB utility */
					/* In HOSTNAME.TESTNAME, the TESTNAME is used as the collector-ID */
					if (h) handle_client(currmsg, sender, h->hostname, (t ? t->name : ""), "", NULL);
					break;

				  default:
					/* Count individual status-messages also */
					update_statistics(currmsg);

					if (h && t && log && (color != -1)) {
						handle_status(currmsg, sender, h->hostname, t->name, grouplist, log, color, downcause, 0, 0);
						set_transport(log, msg, h, (msgfrom != NULL));
					}
					break;
				}
			}

			currmsg = nextmsg;
		} while (currmsg);
	}
	else if (strncmp(msg->buf, "meta", 4) == 0) {
		char *currmsg, *nextmsg;

		currmsg = msg->buf;
		do {
			nextmsg = strstr(currmsg, "\n\nmeta");
			if (nextmsg) { *(nextmsg+1) = '\0'; nextmsg += 2; }

			get_hts(currmsg, sender, origin, &h, &t, NULL, &log, &color, NULL, NULL, 0, 0);
			if (h && t && log && oksender_host(statussenders, (h ? h->ip : NULL), (h ? h->hostname : NULL), msg, currmsg)) {
				handle_meta(currmsg, log);
			}

			currmsg = nextmsg;
		} while (currmsg);
	}
	else if (strncmp(msg->buf, "modify", 6) == 0) {
		char *currmsg, *nextmsg;

		currmsg = msg->buf;
		do {
			nextmsg = strstr(currmsg, "\n\nmodify");
			if (nextmsg) { *(nextmsg+1) = '\0'; nextmsg += 2; }

			get_hts(currmsg, sender, origin, &h, &t, NULL, &log, &color, NULL, NULL, 0, 0);
			if (h && t && log && oksender_host(statussenders, (h ? h->ip : NULL), (h ? h->hostname : NULL), msg, currmsg)) {
				handle_modify(currmsg, log, color);
			}

			currmsg = nextmsg;
		} while (currmsg);
	}
	else if (strncmp(msg->buf, "status", 6) == 0) {
		msgfrom = strstr(msg->buf, "\nStatus message received from ");
		if (msgfrom) {
			sscanf(msgfrom, "\nStatus message received from %45s\n", sender);
			*msgfrom = '\0';
		}

		if (statussenders) {
			*knownip = '\0';
			get_hts_ip(msg->buf, sender, origin, &h, &t, &grouplist, &log, &color, &downcause, NULL, 0, 0, knownip, &knownname);
			if (!oksender_host(statussenders, (*knownip ? knownip : NULL), knownname, msg, msg->buf)) goto done;
		}

		get_hts(msg->buf, sender, origin, &h, &t, &grouplist, &log, &color, &downcause, NULL, 1, 1);
		if (h && dbgfd && dbghost && (strcasecmp(h->hostname, dbghost) == 0)) {
			fprintf(dbgfd, "\n---- status message from %s ----\n%s---- end message ----\n", sender, msg->buf);
			fflush(dbgfd);
		}

		switch (color) {
		  case COL_PURPLE:
			errprintf("Ignored PURPLE status update from %s for %s.%s\n",
				  sender, (h ? h->hostname : "<unknown>"), (t ? t->name : "unknown"));
			break;

		  case COL_CLIENT:
			/* Pseudo color, allows us to send "client" data from a standard BB utility */
			/* In HOSTNAME.TESTNAME, the TESTNAME is used as the collector-ID */
			if (h) handle_client(msg->buf, sender, h->hostname, (t ? t->name : ""), "", NULL);
			break;

		  default:
			if (h && t && log && (color != -1)) {
				handle_status(msg->buf, sender, h->hostname, t->name, grouplist, log, color, downcause, 0, 0);
				set_transport(log, msg, h, (msgfrom != NULL));
			}
			break;
		}
	}
	else if (strncmp(msg->buf, "data", 4) == 0) {
		char *hostname = NULL, *testname = NULL;
		char *bhost, *ehost, *btest;
		char savechar;

		msgfrom = strstr(msg->buf, "\nStatus message received from ");
		if (msgfrom) {
			sscanf(msgfrom, "\nStatus message received from %45s\n", sender);
			*msgfrom = '\0';
		}

		bhost = msg->buf + strlen("data"); bhost += strspn(bhost, " \t");
		ehost = bhost + strcspn(bhost, " \t\r\n");
		savechar = *ehost; *ehost = '\0';

		btest = strrchr(bhost, '.');
		if (btest) {
			*btest = '\0';
			hostname = strdup(bhost);
			uncommafy(hostname);	/* For BB compatibility */
			*btest = '.';
			testname = strdup(btest+1);

			if (*hostname == '\0') { errprintf("Invalid data message from %s - blank hostname\n", sender); xfree(hostname); hostname = NULL; }
			if (*testname == '\0') { errprintf("Invalid data message from %s - blank testname\n", sender); xfree(testname); testname = NULL; }
		}
		else {
			errprintf("Invalid data message - no testname in '%s'\n", bhost);
		}

		*ehost = savechar;

		if (hostname && testname) {
			char *hname, hostip[IP_ADDR_STRLEN];

			MEMDEFINE(hostip);

			hname = knownhost(hostname, hostip, ghosthandling);

			if (hname == NULL) {
				hname = log_ghost(hostname, sender, msg->buf);
			}

			if (hname == NULL) {
				/* Ignore it */
			}
			else if (!oksender_host(statussenders, hostip, hname, msg, msg->buf)) {
				/* Invalid sender */
				errprintf("Invalid data message - sender %s not allowed for host %s\n", sender, hostname);
			}
			else {
				handle_data(msg->buf, sender, origin, hname, testname);
			}

			xfree(hostname); xfree(testname);

			MEMUNDEFINE(hostip);
		}
	}
	else if (strncmp(msg->buf, "summary", 7) == 0) {
		/* Summaries are always allowed. Or should we ? */
		get_hts(msg->buf, sender, origin, &h, &t, NULL, &log, &color, NULL, NULL, 1, 1);
		if (h && t && log && (color != -1)) {
			handle_status(msg->buf, sender, h->hostname, t->name, NULL, log, color, NULL, 0, 0);
			set_transport(log, msg, h, 0);
		}
	}
	else if ((strncmp(msg->buf, "notes", 5) == 0) || (strncmp(msg->buf, "usermsg", 7) == 0)) {
		char *id = NULL;

		{
			/* Get the message ID */
			char *bid, *eid;
			char savechar;

			bid = msg->buf + strcspn(msg->buf, " \t\r\n"); bid += strspn(bid, " \t");
			eid = bid + strcspn(bid, " \t\r\n");
			savechar = *eid; *eid = '\0';
			id = strdup(bid);
			*eid = savechar;

			uncommafy(id);	/* For BB compatibility */
		}

		/* 
		 * We don't validate the ID, because "notes" may also send messages
		 * for documenting pages or column-names. And the "usermsg" stuff can be
		 * anything in the "ID" field. So we just insist that there IS an ID.
		 */
		if (*id) {
			if (*msg->buf == 'n') {
				/* "notes" message */
				if (!oksender_addr(maintsenders, NULL, (struct sockaddr *)&msg->addr, msg->buf)) {
					/* Invalid sender */
					errprintf("Invalid notes message - sender %s not allowed for host %s\n", 
						  sender, id);
				}
				else {
					handle_notes(msg->buf, sender, id);
				}
			}
			else if (*msg->buf == 'u') {
				/* "usermsg" message */
				if (!oksender_addr(statussenders, NULL, (struct sockaddr *)&msg->addr, msg->buf)) {
					/* Invalid sender */
					errprintf("Invalid user message - sender %s not allowed for host %s\n", 
						  sender, id);
				}
				else {
					handle_usermsg(msg->buf, sender, id);
				}
			}
		}
		else {
			errprintf("Invalid notes/user message from %s - blank ID\n", sender); 
		}

		xfree(id);
	}
	else if (strncmp(msg->buf, "enable", 6) == 0) {
		handle_enadis(1, msg, sender);
	}
	else if (strncmp(msg->buf, "disable", 7) == 0) {
		handle_enadis(0, msg, sender);
	}
	else if (strncmp(msg->buf, "config", 6) == 0) {
		char *conffn, *p;

		if (!oksender_addr(statussenders, NULL, (struct sockaddr *)&msg->addr, msg->buf)) goto done;

		p = msg->buf + 6; p += strspn(p, " \t");
		p = strtok(p, " \t\r\n");
		conffn = strdup(p);
		xfree(msg->buf);
		if (conffn && (strstr(conffn, "../") == NULL) && (get_config(conffn, msg) == 0) ) {
			msg->doingwhat = RESPONDING;
			msg->bufp = msg->buf;
		}
		xfree(conffn);
	}
	else if (allow_downloads && (strncmp(msg->buf, "download", 8) == 0)) {
		char *fn, *p;

		if (!oksender_addr(statussenders, NULL, (struct sockaddr *)&msg->addr, msg->buf)) goto done;

		p = msg->buf + 8; p += strspn(p, " \t");
		p = strtok(p, " \t\r\n");
		fn = strdup(p);
		xfree(msg->buf);
		if (fn && (strstr(fn, "../") == NULL) && (get_binary(fn, msg) == 0) ) {
			msg->doingwhat = RESPONDING;
			msg->bufp = msg->buf;
		}
		xfree(fn);
	}
	else if (strncmp(msg->buf, "flush filecache", 15) == 0) {
		flush_filecache();
	}
	else if ( (strcmp(msg->buf, "reload") == 0) || (strcmp(msg->buf, "rotate") == 0) ) {
		posttoall(msg->buf);
	}
	else if (strncmp(msg->buf, "query ", 6) == 0) {
		*knownip = '\0';
		get_hts_ip(msg->buf, sender, origin, &h, &t, NULL, &log, &color, NULL, NULL, 0, 0, knownip, &knownname);
		if (!oksender_host(statussenders, (*knownip ? knownip : NULL), knownname, msg, msg->buf)) goto done;

		if (log) {
			xfree(msg->buf);
			msg->doingwhat = RESPONDING;
			if (log->message) {
				unsigned char *bol, *eoln;
				int msgcol;
				char response[500];

				bol = msg_data(log->message, 0);
				msgcol = parse_color(bol);
				if (msgcol != -1) {
					/* Skip the color - it may be different in real life */
					bol += strlen(colorname(msgcol));
					bol += strspn(bol, " \t");
				}
				eoln = strchr(bol, '\n'); if (eoln) *eoln = '\0';
				snprintf(response, sizeof(response), "%s %s\n", colorname(log->color), bol);
				response[sizeof(response)-1] = '\0';
				if (eoln) *eoln = '\n';

				msg->buf = msg->bufp = strdup(response);
				msg->buflen = strlen(msg->buf);
			}
			else {
				msg->buf = msg->bufp = strdup("");
				msg->buflen = 0;
			}
		}
	}
	else if ((strncmp(msg->buf, "xymondlog ", 10) == 0) || (strncmp(msg->buf, "hobbitdlog ", 11) == 0)) {
		/* 
		 * Request for a single status log
		 * xymondlog HOST.TEST [fields=FIELDLIST]
		 *
		 */

		hostfilter_rec_t *logfilter;
		boardfield_t *logfields;
		char *fields;
		int acklevel = -1;

		if (!oksender_addr(wwwsenders, NULL, (struct sockaddr *)&msg->addr, msg->buf)) goto done;

		logfilter = setup_filter(msg->buf, &fields, &acklevel, NULL);
		if (!fields) fields = "hostname,testname,color,flags,lastchange,logtime,validtime,acktime,disabletime,sender,cookie,ackmsg,dismsg,client,modifiers";
		logfields = setup_fields(fields);

		log = find_log(logfilter, &h);
		if (log) {
			strbuffer_t *logdata;

			flush_acklist(log, 0);
			if (log->message == NULL) {
				errprintf("%s.%s has a NULL message\n", log->host->hostname, log->test->name);
				log->message = strdup("No data");
				log->msgsz = strlen(log->message) + 1;
			}

			xfree(msg->buf);
			logdata = newstrbuffer(20480);
			logdata = generate_outbuf(&logdata, logfields, h, log, acklevel);
			addtobuffer(logdata, msg_data(log->message, 0));

			msg->doingwhat = RESPONDING;
			msg->buflen = STRBUFLEN(logdata);
			msg->bufp = msg->buf = grabstrbuffer(logdata);
		}

		clear_filter(logfilter);
		xfree(logfields);
	}
	else if ((strncmp(msg->buf, "xymondxlog ", 11) == 0) || (strncmp(msg->buf, "hobbitdxlog ", 12) == 0)) {
		/* 
		 * Request for a single status log in XML format
		 * xymondxlog HOST.TEST
		 *
		 */
		if (!oksender_addr(wwwsenders, NULL, (struct sockaddr *)&msg->addr, msg->buf)) goto done;

		get_hts(msg->buf, sender, origin, &h, &t, NULL, &log, &color, NULL, NULL, 0, 0);
		if (log) {
			strbuffer_t *response = newstrbuffer(0);
			xymond_meta_t *mwalk;

			flush_acklist(log, 0);
			if (log->message == NULL) {
				errprintf("%s.%s has a NULL message\n", log->host->hostname, log->test->name);
				log->message = strdup("No data");
				log->msgsz = strlen(log->message) + 1;
			}


			xfree(msg->buf);

			/*
			 * ServerName, Type and TestFlags are host-controlled (TestFlags
			 * is copied verbatim from the status message), so each goes through
			 * addtobuffer_xmlquoted() -- a lone & < > or a stray byte would
			 * otherwise make the whole reply not well-formed. One filter call
			 * per statement, since it writes straight to response.
			 */
			addtobuffer_many(response,
				"<?xml version='1.0' encoding='", htmlcontentcharset(), "'?>\n",
				"<ServerStatus>\n",
				"  <ServerName>", NULL);
			addtobuffer_xmlquoted(response, h->hostname, htmlcontentutf8(), 0);
			addtobuffer_many(response, "</ServerName>\n", "  <Type>", NULL);
			addtobuffer_xmlquoted(response, log->test->name, htmlcontentutf8(), 0);
			addtobuffer_many(response, "</Type>\n",
				"  <Status>", 		colnames[log->color], 			"</Status>\n",
				"  <TestFlags>", NULL);
			addtobuffer_xmlquoted(response, (log->testflags ? log->testflags : ""), htmlcontentutf8(), 0);
			addtobuffer_many(response, "</TestFlags>\n",
				"  <LastChange>", 	timestr(log->lastchange), 		"</LastChange>\n",
				"  <LogTime>", 		timestr(log->logtime), 			"</LogTime>\n",
				"  <ValidTime>", 	timestr(log->validtime), 		"</ValidTime>\n",
				"  <AckTime>", 		timestr(log->acktime), 			"</AckTime>\n",
				"  <DisableTime>", 	timestr(log->enabletime), 		"</DisableTime>\n",
				"  <Sender>", 		log->sender,	"</Sender>\n",
				NULL);
			timestr(-999);

			if (log->cookie && (log->cookieexpires > now))
				addtobuffer_many(response, "  <Cookie>", log->cookie, "</Cookie>\n", NULL);
			else
				addtobuffer(response, "  <Cookie>N/A</Cookie>\n");

			if (log->ackmsg && (log->acktime > now)) {
				addtobuffer(response, "  <AckMsg>");
				addtobuffer_xmlquoted(response, log->ackmsg, htmlcontentutf8(), 1);
				addtobuffer(response, "</AckMsg>\n");
			}
			else
				addtobuffer(response, "  <AckMsg>N/A</AckMsg>\n");

			if (log->dismsg && (log->enabletime > now)) {
				addtobuffer(response, "  <DisMsg>");
				addtobuffer_xmlquoted(response, log->dismsg, htmlcontentutf8(), 1);
				addtobuffer(response, "</DisMsg>\n");
			}
			else
				addtobuffer(response, "  <DisMsg>N/A</DisMsg>\n");

			addtobuffer(response, "  <Message>");
			addtobuffer_xmlquoted(response, msg_data(log->message, 0), htmlcontentutf8(), 1);
			addtobuffer_many(response, "</Message>\n", "</ServerStatus>\n", NULL);

			msg->doingwhat = RESPONDING;
			msg->buflen = STRBUFLEN(response);
			msg->bufp = msg->buf = grabstrbuffer(response);
		}
	}
	else if ((strncmp(msg->buf, "xymondboard", 11) == 0) || (strncmp(msg->buf, "hobbitdboard", 12) == 0)) {
		/* 
		 * Request for a summmary of all known status logs
		 *
		 */
		xtreePos_t hosthandle;
		xymond_hostlist_t *hwalk;
		xymond_log_t *lwalk, *firstlog;
		time_t *dummytimes;
		static testinfo_t trendstest, infotest, clienttest;
		static xymond_log_t trendslogrec, infologrec, clientlogrec;
		static int faketestinit = 0;
		hostfilter_rec_t *logfilter;
		boardfield_t *logfields;
		char *fields = NULL;
		int acklevel = -1, havehostfilter = 0;
		strbuffer_t *response;
		static unsigned int lastboardsize = 0;

		if (!oksender_addr(wwwsenders, NULL, (struct sockaddr *)&msg->addr, msg->buf)) goto done;

		logfilter = setup_filter(msg->buf, &fields, &acklevel, &havehostfilter);
		if (!fields) fields = "hostname,testname,color,flags,lastchange,logtime,validtime,acktime,disabletime,sender,cookie,line1";
		logfields = setup_fields(fields);

		response = newstrbuffer(lastboardsize);

		/* Setup fake log-records for the "clientlog", "info" and "trends" data. */
		dummytimes = (time_t *)calloc((flapcount > 0) ? flapcount : 1, sizeof(time_t));

		if (!faketestinit) {
			memset(&clienttest, 0, sizeof(clienttest));
			clienttest.name = xgetenv("CLIENTCOLUMN");
			memset(&clientlogrec, 0, sizeof(clientlogrec));
			clientlogrec.test = &clienttest;

			memset(&infotest, 0, sizeof(infotest));
			infotest.name = xgetenv("INFOCOLUMN");
			memset(&infologrec, 0, sizeof(infologrec));
			infologrec.test = &infotest;

			memset(&trendstest, 0, sizeof(trendstest));
			trendstest.name = xgetenv("TRENDSCOLUMN");
			memset(&trendslogrec, 0, sizeof(trendslogrec));
			trendslogrec.test = &trendstest;

			clientlogrec.color = infologrec.color = trendslogrec.color = COL_GREEN;
			/* The rest of these records is zeroed, and zero is COL_GREEN, so a
			 * color field left at it does not read as "no color" -- it reads as
			 * green, which for a color-history field means something happened.
			 * These rows have no history: they are generated per request. */
			clientlogrec.prevchangecolor = infologrec.prevchangecolor = trendslogrec.prevchangecolor = NO_COLOR;
			clientlogrec.pregapcolor = infologrec.pregapcolor = trendslogrec.pregapcolor = NO_COLOR;
			clientlogrec.gapreportedcolor = infologrec.gapreportedcolor = trendslogrec.gapreportedcolor = NO_COLOR;
			clientlogrec.message = infologrec.message = trendslogrec.message = "";
			faketestinit = 1;
		}
		clientlogrec.lastchange = infologrec.lastchange = trendslogrec.lastchange = 0;
		clientlogrec.flapchange = infologrec.flapchange = trendslogrec.flapchange = dummytimes;


		for (hosthandle = xtreeFirst(rbhosts); (hosthandle != xtreeEnd(rbhosts)); hosthandle = xtreeNext(rbhosts, hosthandle)) {
			hwalk = xtreeData(rbhosts, hosthandle);
			if (!hwalk) {
				errprintf("host-tree has a record with no data\n");
				continue;
			}

			/* If there is a hostname filter, drop the "summary" 'hosts' */
			if (havehostfilter && (hwalk->hosttype != H_NORMAL)) continue;

			firstlog = hwalk->logs;

			if (hwalk->hosttype == H_NORMAL) {
				void *hinfo = hostinfo(hwalk->hostname);

				if (!hinfo) {
					errprintf("Hostname '%s' in tree, but no host-info\n", hwalk->hostname);
					continue;
				}

				/* Host/pagename filter */
				if (!match_host_filter(hinfo, logfilter, 0, NULL)) continue;

				/* Handle NOINFO, NOCLIENT and NOTRENDS here */
				if (hwalk->clientmsgs && !xmh_item(hinfo, XMH_FLAG_NOCLIENT)) {
					clientlogrec.next = firstlog;
					firstlog = &clientlogrec;
				}
				if (!xmh_item(hinfo, XMH_FLAG_NOINFO)) {
					infologrec.next = firstlog;
					firstlog = &infologrec;
				}
				if (!xmh_item(hinfo, XMH_FLAG_NOTRENDS)) {
					trendslogrec.next = firstlog;
					firstlog = &trendslogrec;
				}
			}

			clientlogrec.host = trendslogrec.host = infologrec.host = hwalk;

			/*
			 * The client column is the host's last client message: show where
			 * it came from and how, as the statuses derived from it do
			 * (set_transport()). The info and trends rows are made up here,
			 * from nothing that arrived, so they keep neither.
			 */
			snprintf(clientlogrec.sender, sizeof(clientlogrec.sender), "%s", hwalk->clientsender);
			snprintf(clientlogrec.transport, sizeof(clientlogrec.transport), "%s", hwalk->clienttransport);

			for (lwalk = firstlog; (lwalk); lwalk = lwalk->next) {
				if (!match_test_filter(lwalk, logfilter)) continue;

				if (lwalk->message == NULL) {
					errprintf("%s.%s has a NULL message\n", lwalk->host->hostname, lwalk->test->name);
					lwalk->message = strdup("No data");
					lwalk->msgsz = strlen(lwalk->message) + 1;
				}

				response = generate_outbuf(&response, logfields, hwalk, lwalk, acklevel);
			}
		}

		if (STRBUFLEN(response) > lastboardsize) lastboardsize = STRBUFLEN(response);

		xfree(msg->buf);
		msg->doingwhat = RESPONDING;
		msg->buflen = STRBUFLEN(response);
		msg->bufp = msg->buf = grabstrbuffer(response);

		clear_filter(logfilter);
		xfree(logfields);
		xfree(dummytimes);
	}
	else if ((strncmp(msg->buf, "xymondxboard", 12) == 0) || (strncmp(msg->buf, "hobbitdxboard", 13) == 0)) {
		/* 
		 * Request for a summmary of all known status logs in XML format
		 *
		 */
		xtreePos_t hosthandle;
		xymond_hostlist_t *hwalk;
		xymond_log_t *lwalk;
		hostfilter_rec_t *logfilter;
		char *fields = NULL;
		int acklevel = -1, havehostfilter = 0;
		static unsigned int lastboardsize = 0;
		strbuffer_t *response;


		if (!oksender_addr(wwwsenders, NULL, (struct sockaddr *)&msg->addr, msg->buf)) goto done;

		logfilter = setup_filter(msg->buf, &fields, &acklevel, &havehostfilter);

		response = newstrbuffer(lastboardsize);

		addtobuffer_many(response, "<?xml version='1.0' encoding='", htmlcontentcharset(), "'?>\n", NULL);
		addtobuffer(response, "<StatusBoard>\n");

		for (hosthandle = xtreeFirst(rbhosts); (hosthandle != xtreeEnd(rbhosts)); hosthandle = xtreeNext(rbhosts, hosthandle)) {
			hwalk = xtreeData(rbhosts, hosthandle);
			if (!hwalk) {
				errprintf("host-tree has a record with no data\n");
				continue;
			}

			/* If there is a hostname filter, drop the "summary" 'hosts' */
			if (havehostfilter && (hwalk->hosttype != H_NORMAL)) continue;

			if (hwalk->hosttype == H_NORMAL) {
				void *hinfo;
				hinfo = hostinfo(hwalk->hostname);

				if (!hinfo) {
					errprintf("Hostname '%s' in tree, but no host-info\n", hwalk->hostname);
					continue;
				}

				/* Host/pagename filter */
				if (!match_host_filter(hinfo, logfilter, 0, NULL)) continue;
			}

			for (lwalk = hwalk->logs; (lwalk); lwalk = lwalk->next) {
				char *eoln;

				if (!match_test_filter(lwalk, logfilter)) continue;

				if (lwalk->message == NULL) {
					errprintf("%s.%s has a NULL message\n", lwalk->host->hostname, lwalk->test->name);
					lwalk->message = strdup("No data");
					lwalk->msgsz = strlen(lwalk->message) + 1;
				}

				eoln = strchr(lwalk->message, '\n');
				if (eoln) *eoln = '\0';

				/* Host-controlled fields through addtobuffer_xmlquoted(), one per statement; see xymondxlog above. */
				addtobuffer_many(response,
					"  <ServerStatus>\n",
					"    <ServerName>", NULL);
				addtobuffer_xmlquoted(response, hwalk->hostname, htmlcontentutf8(), 0);
				addtobuffer_many(response, "</ServerName>\n", "    <Type>", NULL);
				addtobuffer_xmlquoted(response, lwalk->test->name, htmlcontentutf8(), 0);
				addtobuffer_many(response, "</Type>\n",
					"    <Status>", colorname(lwalk->color), "</Status>\n",
					"    <TestFlags>", NULL);
				addtobuffer_xmlquoted(response, (lwalk->testflags ? lwalk->testflags : ""), htmlcontentutf8(), 0);
				addtobuffer_many(response, "</TestFlags>\n",
					"    <LastChange>", timestr(lwalk->lastchange), "</LastChange>\n",
					"    <LogTime>", timestr(lwalk->logtime), "</LogTime>\n",
					"    <ValidTime>", timestr(lwalk->validtime), "</ValidTime>\n",
					"    <AckTime>", timestr(lwalk->acktime), "</AckTime>\n",
					"    <DisableTime>", timestr(lwalk->enabletime), "</DisableTime>\n",
					"    <Sender>", lwalk->sender, "</Sender>\n",
					NULL);
				timestr(-999);

				if (lwalk->cookie && (lwalk->cookieexpires > now))
					addtobuffer_many(response, "    <Cookie>", lwalk->cookie, "</Cookie>\n", NULL);
				else
					addtobuffer(response, "    <Cookie>N/A</Cookie>\n");

				addtobuffer(response, "    <MessageSummary>");
				addtobuffer_xmlquoted(response, lwalk->message, htmlcontentutf8(), 1);
				addtobuffer_many(response, "</MessageSummary>\n", "  </ServerStatus>\n", NULL);

				if (eoln) *eoln = '\n';
			}
		}
		addtobuffer(response, "</StatusBoard>\n");

		xfree(msg->buf);
		msg->doingwhat = RESPONDING;
		msg->buflen = STRBUFLEN(response);
		msg->bufp = msg->buf = grabstrbuffer(response);
		if (msg->buflen > lastboardsize) lastboardsize = msg->buflen;

		clear_filter(logfilter);
	}
	else if (strncmp(msg->buf, "hostinfo", 8) == 0) {
		/* 
		 * Request for host configuration info
		 *
		 */
		void *hinfo;
		strbuffer_t *response;
		static unsigned int lastboardsize = 0;
		char *clonehost;

		if (!oksender_addr(wwwsenders, NULL, (struct sockaddr *)&msg->addr, msg->buf)) goto done;

		response = newstrbuffer(lastboardsize);

		clonehost = strstr(msg->buf, " clone=");
		if (clonehost) {
			void *hinfo;

			clonehost += strlen(" clone=");
			hinfo = hostinfo(clonehost);

			if (hinfo) {
				enum xmh_item_t idx;
				char *val;

				for (idx = 0; (idx < XMH_LAST); idx++) {
					val = xmh_item(hinfo, idx);
					if (val) {
						addtobuffer_many(response, xmh_item_id(idx), ":", val, "\n", NULL);
					}
				}

				val = xmh_item_walk(hinfo);
				while (val) {
					addtobuffer_many(response, val, "\n", NULL);
					val = xmh_item_walk(NULL);
				}
			}
		}
		else {
			hostfilter_rec_t *hostfilter;
			boardfield_t *hostfields;
			char *fields = NULL, **tags = NULL;

			hostfilter = setup_filter(msg->buf, &fields, NULL, NULL);
			if (!fields) fields = "XMH_HOSTNAME,XMH_IP,XMH_RAW";
			hostfields = setup_fields(fields);

			for (hinfo = first_host(); (hinfo); hinfo = next_host(hinfo, 0)) {
				if (!match_host_filter(hinfo, hostfilter, 1, &tags)) continue;
				response = generate_hostinfo_outbuf(&response, hostfields, hinfo, tags);
			}
			if (tags) xfree(tags);

			clear_filter(hostfilter);
			xfree(hostfields);
		}

		xfree(msg->buf);
		msg->doingwhat = RESPONDING;
		msg->buflen = STRBUFLEN(response);
		msg->bufp = msg->buf = grabstrbuffer(response);
		if (msg->buflen > lastboardsize) lastboardsize = msg->buflen;
	}

	else if ((strncmp(msg->buf, "xymondack", 9) == 0) || (strncmp(msg->buf, "hobbitdack", 10) == 0) || (strncmp(msg->buf, "ack ack_event", 13) == 0)) {
		/* xymondack COOKIE DURATION TEXT */
		char *p, *cookie, *durstr, *tok, *mcopy;
		int duration;
		xymond_log_t *lwalk;

		if (!oksender_addr(maintsenders, NULL, (struct sockaddr *)&msg->addr, msg->buf)) goto done;

		MEMDEFINE(durstr);

		/*
		 * For just a bit of compatibility with the old BB system,
		 * we will accept an "ack ack_event" message. This allows us
		 * to work with existing acknowledgement scripts.
		 */
		if (strncmp(msg->buf, "xymondack", 9) == 0) p = msg->buf + 9;
		else if (strncmp(msg->buf, "hobbitdack", 10) == 0) p = msg->buf + 10;
		else if (strncmp(msg->buf, "ack ack_event", 13) == 0) p = msg->buf + 13;
		else p = msg->buf;

		cookie = durstr = NULL;
		mcopy = strdup(p);
		tok = strtok(mcopy, " ");
		if (tok) { cookie = tok; tok = strtok(NULL, "\n"); }
		if (tok) durstr = tok;
		if (cookie && durstr) {
			log = find_cookie((*cookie == '-') ? cookie+1 : cookie);
			if (log) {
				duration = durationvalue(durstr);
				if (*cookie == '-') {
					/*
					 * Negative cookies mean to ack all pending alerts for
					 * the host. So loop over the host logs and ack all that
					 * have a valid cookie (i.e. not NULL)
					 */
					for (lwalk = log->host->logs; (lwalk); lwalk = lwalk->next) {
						if (lwalk->cookie) handle_ack(p, sender, lwalk, duration);
					}
				}
				else {
					handle_ack(p, sender, log, duration);
				}
			}
			else {
				errprintf("Cookie %s not found, dropping ack\n", cookie);
			}
		}
		else {
			errprintf("Bogus ack message from %s: '%s'\n", sender, msg->buf);
		}
		xfree(mcopy);

		MEMUNDEFINE(durstr);
	}
	else if (strncmp(msg->buf, "ackinfo ", 8) == 0) {
		/* ackinfo HOST.TEST\nlevel\nvaliduntil\nackedby\nmsg */
		int ackall = 0;

		if (!oksender_addr(maintsenders, NULL, (struct sockaddr *)&msg->addr, msg->buf)) goto done;

		get_hts(msg->buf, sender, origin, &h, &t, NULL, &log, &color, NULL, &ackall, 0, 0);
		if (log) {
			handle_ackinfo(msg->buf, sender, log);
		}
		else if (ackall) {
			xymond_log_t *lwalk;

			for (lwalk = h->logs; (lwalk); lwalk = lwalk->next) {
				if (decide_alertstate(lwalk->color) != A_OK) {
					handle_ackinfo(msg->buf, sender, lwalk);
				}
			}
		}
	}
	else if (strncmp(msg->buf, "drop ", 5) == 0) {
		char *hostname = NULL, *testname = NULL;
		char *p;

		if (!oksender_addr(adminsenders, NULL, (struct sockaddr *)&msg->addr, msg->buf)) goto done;

		p = msg->buf + 4; p += strspn(p, " \t");
		hostname = strtok(p, " \t");
		if (hostname) testname = strtok(NULL, " \t");

		if (hostname && !testname) {
			handle_dropnrename(CMD_DROPHOST, sender, hostname, NULL, NULL);
		}
		else if (hostname && testname) {
			handle_dropnrename(CMD_DROPTEST, sender, hostname, testname, NULL);
		}
	}
	else if (strncmp(msg->buf, "rename ", 7) == 0) {
		char *hostname = NULL, *n1 = NULL, *n2 = NULL;
		char *p;

		if (!oksender_addr(adminsenders, NULL, (struct sockaddr *)&msg->addr, msg->buf)) goto done;

		p = msg->buf + 6; p += strspn(p, " \t");
		hostname = strtok(p, " \t");
		if (hostname) n1 = strtok(NULL, " \t");
		if (n1) n2 = strtok(NULL, " \t");

		if (hostname && n1 && !n2) {
			/* Host rename */
			handle_dropnrename(CMD_RENAMEHOST, sender, hostname, n1, NULL);
		}
		else if (hostname && n1 && n2) {
			/* Test rename */
			handle_dropnrename(CMD_RENAMETEST, sender, hostname, n1, n2);
		}
	}
	else if ((strcmp(msg->buf, "hostdatasave") == 0) || (strncmp(msg->buf, "hostdatasave ", 13) == 0)) {
		char *hostname, *canonhostname, *ttltext, *endp, *extra, *p;
		char hostip[IP_ADDR_STRLEN];
		char response[1024];
		long ttlminutes = HOSTDATASAVE_DEFAULT_TTL;
		xtreePos_t hosthandle;
		xymond_hostlist_t *hwalk;
		int validrequest = 1;

		if (!oksender_addr(adminsenders, NULL, (struct sockaddr *)&msg->addr, msg->buf)) goto done;

		p = msg->buf + strlen("hostdatasave"); p += strspn(p, " \t");
		hostname = strtok(p, " \t");
		ttltext = strtok(NULL, " \t");
		extra = strtok(NULL, " \t");
		if (ttltext) {
			errno = 0;
			ttlminutes = strtol(ttltext, &endp, 10);
			if ((errno == ERANGE) || (*ttltext == '\0') || (*endp != '\0') ||
			    (ttlminutes <= 0) || (ttlminutes > HOSTDATASAVE_MAX_TTL)) validrequest = 0;
		}
		if (!hostname || extra) validrequest = 0;

		canonhostname = (validrequest ? knownhost(hostname, hostip, GH_IGNORE) : NULL);
		if (!validrequest) {
			snprintf(response, sizeof(response), "ERROR: hostdatasave requires HOSTNAME and an optional lifetime from 1 to %d minutes\n", HOSTDATASAVE_MAX_TTL);
		}
		else if (!canonhostname) {
			snprintf(response, sizeof(response), "ERROR: unknown host %s\n", hostname);
		}
		else if (!clientsavemem) {
			snprintf(response, sizeof(response), "ERROR: cached client messages are disabled\n");
		}
		else if (semctl(clichgchn->semid, CLIENTCOUNT, GETVAL) <= 0) {
			snprintf(response, sizeof(response), "ERROR: no CLICHG channel reader is listening\n");
		}
		else {
			hosthandle = xtreeFind(rbhosts, canonhostname);
			if (hosthandle == xtreeEnd(rbhosts)) {
				hwalk = create_hostlist_t(canonhostname, hostip);
				hostcount++;
			}
			else {
				hwalk = xtreeData(rbhosts, hosthandle);
			}
			hwalk->hostdatasaveexpires = gettimer() + (ttlminutes * 60);
			snprintf(response, sizeof(response), "OK: next client report for %s armed for %ld minutes\n", canonhostname, ttlminutes);
		}

		msg->doingwhat = RESPONDING;
		xfree(msg->buf);
		msg->bufp = msg->buf = strdup(response);
		msg->buflen = strlen(msg->buf);
	}
	else if (strncmp(msg->buf, "dummy", 5) == 0) {
		/* Do nothing */
	}
	else if (strncmp(msg->buf, "ping", 4) == 0) {
		/* Tell them we're here */
		char id[128];

		snprintf(id, sizeof(id), "xymond %s\n", VERSION);
		msg->doingwhat = RESPONDING;
		xfree(msg->buf);
		msg->bufp = msg->buf = strdup(id);
		msg->buflen = strlen(msg->buf);
	}
	else if (strncmp(msg->buf, "notify", 6) == 0) {
		if (!oksender_addr(maintsenders, NULL, (struct sockaddr *)&msg->addr, msg->buf)) goto done;
		get_hts(msg->buf, sender, origin, &h, &t, NULL, &log, &color, NULL, NULL, 0, 0);
		if (h && t) handle_notify(msg->buf, sender, h->hostname, t->name);
	}
	else if (strncmp(msg->buf, "schedule", 8) == 0) {
		char *cmd;

		/*
		 * Schedule a later command. This is either
		 * "schedule" - no params: list the currently scheduled commands.
		 * "schedule TIME COMMAND": Add a COMMAND to run at TIME.
		 * "schedule cancel ID": Cancel the scheduled command with id ID.
		 */
		cmd = msg->buf + 8; cmd += strspn(cmd, " ");

		if (strlen(cmd) == 0) {
			strbuffer_t *response = newstrbuffer(0);
			scheduletask_t *swalk;
			char tbuf[50];

			for (swalk = schedulehead; (swalk); swalk = swalk->next) {
				snprintf(tbuf, sizeof(tbuf), "%d|%d", swalk->id, (int)swalk->executiontime);
				addtobuffer_many(response, tbuf, "|", swalk->sender, "|", nlencode(swalk->command), "\n", NULL);
			}

			xfree(msg->buf);
			msg->doingwhat = RESPONDING;
			msg->buflen = STRBUFLEN(response);
			msg->bufp = msg->buf = grabstrbuffer(response);
		}
		else {
			if (strncmp(cmd, "cancel", 6) != 0) {
				scheduletask_t *newitem = (scheduletask_t *)malloc(sizeof(scheduletask_t));

				newitem->id = nextschedid++;
				newitem->executiontime = (time_t) atoi(cmd);
				cmd += strspn(cmd, "0123456789");
				cmd += strspn(cmd, " ");
				newitem->sender = strdup(sender);
				newitem->command = strdup(cmd);
				newitem->next = schedulehead;
				schedulehead = newitem;
			}
			else {
				scheduletask_t *swalk, *sprev;
				int id;
				
				id = atoi(cmd + 6);
				swalk = schedulehead; sprev = NULL; 
				while (swalk && (swalk->id != id)) {
					sprev = swalk; 
					swalk = swalk->next;
				}

				if (swalk) {
					xfree(swalk->sender);
					xfree(swalk->command);
					if (sprev == NULL) {
						schedulehead = swalk->next;
					}
					else {
						sprev->next = swalk->next;
					}
					xfree(swalk);
				}
			}
		}
	}
	else if ((strncmp(msg->buf, "client", 6) == 0) && ((*(msg->buf+6) == ' ') ||(*(msg->buf+6) == '/'))) {
		/* "client[/COLLECTORID] HOSTNAME.CLIENTOS CLIENTCLASS" */
		char *hostname = NULL, *clientos = NULL, *clientclass = NULL, *collectorid = NULL;
		char *hname = NULL;
		char *line1, *p;
		char savech = '\0';

		msgfrom = strstr(msg->buf, "\n[proxy]\n");
		if (msgfrom) {
			char *ipline = strstr(msgfrom, "\nClientIP:");
			if (ipline) { 
				sscanf(ipline, "\nClientIP:%45s\n", sender);
			}
		}

		p = msg->buf + strcspn(msg->buf, "\r\n");
		if ((*p == '\r') || (*p == '\n')) {
			savech = *p;
			*p = '\0';
		}
		else {
			p = NULL;
		}
		line1 = strdup(msg->buf); if (p) *p = savech;

		p = strtok(line1, " \t"); /* Skip the client keyword */
		if (p) collectorid = strchr(p, '/');
		if (collectorid) collectorid++;
		if (p) hostname = strtok(NULL, " \t"); /* Actually, HOSTNAME.CLIENTOS */
		if (hostname) {
			clientos = strrchr(hostname, '.'); 
			if (clientos) { *clientos = '\0'; clientos++; }
			uncommafy(hostname);

			/* Only the default client (which has no collector-ID) can set the client class */
			if (!collectorid) clientclass = strtok(NULL, " \t");
		}

		if (hostname && clientos) {
			char hostip[IP_ADDR_STRLEN];

			MEMDEFINE(hostip);

			hname = knownhost(hostname, hostip, ghosthandling);

			if (hname == NULL) {
				hname = log_ghost(hostname, sender, msg->buf);
			}

			if (hname == NULL) {
				/* Ignore it */
			}
			else if (!oksender_host(statussenders, hostip, hname, msg, msg->buf)) {
				/* Invalid sender */
				errprintf("Invalid client message - sender %s not allowed for host %s\n", sender, hostname);
				hname = NULL;
			}
			else {
				void *hinfo = hostinfo(hname);

				if (xtreeFind(rbhosts, hname) == xtreeEnd(rbhosts)) {
					/* No hostlist record */
					(void *)create_hostlist_t(hname, hostip);
					hostcount++;
				}

				if (hinfo) {
					if (clientos) xmh_set_item(hinfo, XMH_OS, clientos);
					if (clientclass) {
						/*
						 * If the client sends an explicit class,
						 * save it for later use unless there is an
						 * explicit override (XMH_CLASS is alread set).
						 */
						char *forcedclass = xmh_item(hinfo, XMH_CLASS);

						if (!forcedclass) 
							xmh_set_item(hinfo, XMH_CLASS, clientclass);
						else 
							clientclass = forcedclass;
					}
				}

				handle_client(msg->buf, sender, hname, collectorid, clientos, clientclass);

				/* Remember how it came, for the statuses derived from it: see set_transport() */
				{
					xtreePos_t hh = xtreeFind(rbhosts, hname);

					if (hh != xtreeEnd(rbhosts)) {
						xymond_hostlist_t *hrec = (xymond_hostlist_t *)xtreeData(rbhosts, hh);
						transport_text(hrec->clienttransport, sizeof(hrec->clienttransport), msg, hname);
						snprintf(hrec->clientsender, sizeof(hrec->clientsender), "%s", sender);
					}
				}
			}

			MEMUNDEFINE(hostip);
		}

		if (hname) {
			char *cfg;
			
			cfg = get_clientconfig(hname, clientclass, clientos);
			if (cfg) {
				msg->doingwhat = RESPONDING;
				xfree(msg->buf);
				msg->bufp = msg->buf = strdup(cfg);
				msg->buflen = strlen(msg->buf);
			}
		}

		xfree(line1);
	}
	else if (strncmp(msg->buf, "clientlog ", 10) == 0) {
		char *hostname, *p;
		xtreePos_t hosthandle;
		if (!oksender_addr(wwwsenders, NULL, (struct sockaddr *)&msg->addr, msg->buf)) goto done;

		p = msg->buf + strlen("clientlog"); p += strspn(p, "\t ");
		hostname = p; p += strcspn(p, "\t "); if (*p) { *p = '\0'; p++; }
		p += strspn(p, "\t ");

		hosthandle = xtreeFind(rbhosts, hostname);
		if (hosthandle != xtreeEnd(rbhosts)) {
			xymond_hostlist_t *hwalk;
			hwalk = xtreeData(rbhosts, hosthandle);

			if (hwalk->clientmsgs) {
				char *sections = NULL;
				char *cmsg = totalclientmsg(hwalk->clientmsgs);

				if (strncmp(p, "section=", 8) == 0) sections = strdup(p+8);

				xfree(msg->buf);
				msg->buf = NULL;
				msg->doingwhat = RESPONDING;

				if (!sections) {
					msg->bufp = msg->buf = strdup(cmsg);
					msg->buflen = strlen(msg->buf);
				}
				else {
					char *onesect;
					strbuffer_t *resp;

					onesect = strtok(sections, ",");
					resp = newstrbuffer(0);
					while (onesect) {
						char *sectmarker = (char *)malloc(strlen(onesect) + 4);
						char *beginp, *endp;

						sprintf(sectmarker, "\n[%s]", onesect);
						beginp = strstr(cmsg, sectmarker);
						if (beginp) {
							beginp += 1; /* Skip the newline */
							endp = strstr(beginp, "\n[");
							if (endp) { endp++; *endp = '\0'; }
							addtobuffer(resp, beginp);
							if (endp) *endp = '[';
						}

						xfree(sectmarker);
						onesect = strtok(NULL, ",");
					}

					msg->buflen = STRBUFLEN(resp);
					msg->buf = grabstrbuffer(resp);
					if (!msg->buf) msg->buf = strdup("");
					msg->bufp = msg->buf;
					xfree(sections);
				}
			}
		}
	}
	else if (strncmp(msg->buf, "ghostlist", 9) == 0) {
		if (oksender_addr(wwwsenders, NULL, (struct sockaddr *)&msg->addr, msg->buf)) {
			xtreePos_t ghandle;
			ghostlist_t *gwalk;
			strbuffer_t *resp;
			char msgline[1024];

			resp = newstrbuffer(0);

			for (ghandle = xtreeFirst(rbghosts); (ghandle != xtreeEnd(rbghosts)); ghandle = xtreeNext(rbghosts, ghandle)) {
				gwalk = (ghostlist_t *)xtreeData(rbghosts, ghandle);
				snprintf(msgline, sizeof(msgline), "%s|%s|%ld\n", 
					 gwalk->name, gwalk->sender, (long int)(gwalk->tstamp + timeroffset));
				addtobuffer(resp, msgline);
			}

			msg->doingwhat = RESPONDING;
			xfree(msg->buf);
			msg->buflen = STRBUFLEN(resp);
			msg->buf = grabstrbuffer(resp);
			if (!msg->buf) msg->buf = strdup("");
			msg->bufp = msg->buf;
		}
	}

	else if (strncmp(msg->buf, "multisrclist", 12) == 0) {
		if (oksender_addr(wwwsenders, NULL, (struct sockaddr *)&msg->addr, msg->buf)) {
			xtreePos_t mhandle;
			multisrclist_t *mwalk;
			strbuffer_t *resp;
			char msgline[1024];

			resp = newstrbuffer(0);

			for (mhandle = xtreeFirst(rbmultisrc); (mhandle != xtreeEnd(rbmultisrc)); mhandle = xtreeNext(rbmultisrc, mhandle)) {
				mwalk = (multisrclist_t *)xtreeData(rbmultisrc, mhandle);
				snprintf(msgline, sizeof(msgline), "%s|%s|%s|%ld\n", 
					 mwalk->id, mwalk->senders[0], mwalk->senders[1], (long int)(mwalk->tstamp + timeroffset));
				addtobuffer(resp, msgline);
			}

			msg->doingwhat = RESPONDING;
			xfree(msg->buf);
			msg->buflen = STRBUFLEN(resp);
			msg->buf = grabstrbuffer(resp);
			if (!msg->buf) msg->buf = strdup("");
			msg->bufp = msg->buf;
		}
	}
	else if (strncmp(msg->buf, "senderstats", 11) == 0) {
		xtreePos_t handle;
		senderstats_t *rec;
		strbuffer_t *resp;
		char msgline[1024];

		resp = newstrbuffer(0);

		for (handle = xtreeFirst(rbsenders); (handle != xtreeEnd(rbsenders)); handle = xtreeNext(rbsenders, handle)) {
			rec = (senderstats_t *)xtreeData(rbsenders, handle);
			snprintf(msgline, sizeof(msgline), "%s %lu\n", rec->senderip, rec->msgcount);
			addtobuffer(resp, msgline);
		}

		msg->doingwhat = RESPONDING;
		xfree(msg->buf);
		msg->buflen = STRBUFLEN(resp);
		msg->buf = grabstrbuffer(resp);
		if (!msg->buf) msg->buf = strdup("");
		msg->bufp = msg->buf;
	}

done:
	if (nesting == 1) {
		if (msg->doingwhat == RESPONDING) {
			shutdown(msg->sock, SHUT_RD);
		}
		else if (msg->sock >= 0) {
			tls_close(msg);
			shutdown(msg->sock, SHUT_RDWR);
			close(msg->sock);
			msg->sock = -1;
		}

	}

	MEMUNDEFINE(sender);

	dbgprintf("<- do_message/%d\n", nesting);
	nesting--;
}


void save_checkpoint(void)
{
	char *tempfn;
	FILE *fd;
	xtreePos_t hosthandle;
	xymond_hostlist_t *hwalk;
	xymond_log_t *lwalk;
	time_t now = getcurrenttime(NULL);
	scheduletask_t *swalk;
	ackinfo_t *awalk;
	int iores = 0;
	int gapopen = 0;

	if (checkpointfn == NULL) return;

	dbgprintf("-> save_checkpoint\n");
	tempfn = malloc(strlen(checkpointfn) + 20);
	sprintf(tempfn, "%s.%d", checkpointfn, (int)now);
	fd = fopen(tempfn, "w");
	if (fd == NULL) {
		errprintf("Cannot open checkpoint file %s : %s\n", tempfn, strerror(errno));
		xfree(tempfn);
		return;
	}

	for (hosthandle = xtreeFirst(rbhosts); ((hosthandle != xtreeEnd(rbhosts)) && (iores >= 0)); hosthandle = xtreeNext(rbhosts, hosthandle)) {
		char *msgstr;

		hwalk = xtreeData(rbhosts, hosthandle);

		for (lwalk = hwalk->logs; (lwalk); lwalk = lwalk->next) {
			if (lwalk->dismsg && (lwalk->enabletime < now) && (lwalk->enabletime != DISABLED_UNTIL_OK)) {
				xfree(lwalk->dismsg);
				lwalk->dismsg = NULL;
				lwalk->enabletime = 0;
			}
			if (lwalk->ackmsg && (lwalk->acktime < now)) {
				xfree(lwalk->ackmsg);
				lwalk->ackmsg = NULL;
				lwalk->acktime = 0;
			}
			flush_acklist(lwalk, 0);
			iores = fprintf(fd, "@@XYMONDCHK-V1|%s|%s|%s|%s|%s|%s|%s|%d|%d|%d|%d|%d|%s|%d|%s", 
				lwalk->origin, hwalk->hostname, lwalk->test->name, lwalk->sender,
				colnames[lwalk->color], 
				(lwalk->testflags ? lwalk->testflags : ""),
				colnames[lwalk->oldcolor],
				(int)lwalk->logtime, (int) lwalk->lastchange, (int) lwalk->validtime,
				(int) lwalk->enabletime, (int) lwalk->acktime, 
				(lwalk->cookie ? lwalk->cookie : ""), (int) lwalk->cookieexpires,
				nlencode(lwalk->message));
			if (lwalk->dismsg) msgstr = nlencode(lwalk->dismsg); else msgstr = "";
			if (iores >= 0) iores = fprintf(fd, "|%s", msgstr);
			if (lwalk->ackmsg) msgstr = nlencode(lwalk->ackmsg); else msgstr = "";
			if (iores >= 0) iores = fprintf(fd, "|%s", msgstr);
			if (iores >= 0) iores = fprintf(fd, "|%d|%d", (int)lwalk->redstart, (int)lwalk->yellowstart);
			if (iores >= 0) iores = fprintf(fd, "\n");

			/*
			 * Own record, not extra fields on the status record: that one is
			 * positional and its reader errors on any field it does not know,
			 * so appending would make an older xymond discard the whole board
			 * on a rollback. Unrecognised ".name." records are already skipped
			 * by every released reader. Written only when there is state.
			 */
			/*
			 * flapchange[0] alone is not state worth carrying -- every log is
			 * seeded with its creation time, on both paths -- and testing it
			 * would put a record after every status. Real history means two.
			 *
			 * A gap lasts as long as the substitution that opened it:
			 * update_gapstate() opens it and closes it, with the bridge
			 * window nowhere in that lifetime. Saved only while the window held, prevgapcolor answered
			 * "none" after an unrelated restart on an override still in force,
			 * and a disable or DOWNTIME outlives two hours routinely. The
			 * window still decides the hold-time, where it always did: in
			 * holdtime_bridges(), at the close. Costs a record per test under a
			 * lasting override.
			 */
			gapopen = (lwalk->pregapcolor != NO_COLOR);

			if ((iores >= 0) && (lwalk->flapping || gapopen ||
					     ((flapcount > 1) && lwalk->flapchange[1]))) {
				int fi;

				/* long, not int: truncating these to 32 bits would
				 * return negative after 2038, giving hold-times in 1901
				 * and silently disabling flap detection. */
				/*
				 * The gap's validity rides along as a suffix on gapstart
				 * rather than as a field of its own: the record is parsed by
				 * position, so a new field would shift the flap-change list
				 * and misread every checkpoint written before this change.
				 * strtol() stops at the ':', so an older file still restores.
				 * Without it a restored gap came back with defaultvalidity,
				 * and the next checkpoint dropped a gap whose real window was
				 * longer - the hold-time was lost on the second restart.
				 * The reporter's own color rides the same suffix chain, for
				 * the same reason; a file without it restores the pre-gap
				 * color, the reporter's last word as of the open.
				 */
				iores = fprintf(fd, "@@XYMONDCHK-V1|.flapstate.|%s|%s|%d|%s|%s|%s|%ld|%ld:%d:%s|",
						hwalk->hostname, lwalk->test->name,
						lwalk->flapping,
						colnames[lwalk->oldflapcolor], colnames[lwalk->currflapcolor],
						colnames[gapopen ? lwalk->pregapcolor : NO_COLOR],
						(long)(gapopen ? lwalk->pregaplastchange : 0),
						(long)(gapopen ? lwalk->gapstart : 0),
						(gapopen ? lwalk->pregapvalidity : 0),
						colnames[gapopen ? lwalk->gapreportedcolor : NO_COLOR]);
				for (fi = 0; ((fi < flapcount) && (iores >= 0)); fi++)
					iores = fprintf(fd, "%s%ld", ((fi == 0) ? "" : ","), (long)lwalk->flapchange[fi]);
				if (iores >= 0) iores = fprintf(fd, "\n");
			}

			/* Own record rather than a field on one that exists: ".flapstate."
			 * is read by position, so a field appended there rides on its
			 * write condition and on every reader counting to the same place.
			 * An unrecognised ".name." record is skipped, so this one costs an
			 * older xymond nothing, and a file without it restores as "no
			 * previous color" -- which is what those statuses had. */
			if ((iores >= 0) && (lwalk->prevchangecolor != NO_COLOR)) {
				iores = fprintf(fd, "@@XYMONDCHK-V1|.prevchangecolor.|%s|%s|%s\n",
						hwalk->hostname, lwalk->test->name,
						colnames[lwalk->prevchangecolor]);
			}

			for (awalk = lwalk->acklist; (awalk && (iores >= 0)); awalk = awalk->next) {
				iores = fprintf(fd, "@@XYMONDCHK-V1|.acklist.|%s|%s|%d|%d|%d|%d|%s|%s\n",
						hwalk->hostname, lwalk->test->name,
			 			(int)awalk->received, (int)awalk->validuntil, (int)awalk->cleartime,
						awalk->level, awalk->ackedby, awalk->msg);
			}
		}
	}

	for (swalk = schedulehead; (swalk && (iores >= 0)); swalk = swalk->next) {
		iores = fprintf(fd, "@@XYMONDCHK-V1|.task.|%d|%d|%s|%s\n", 
			swalk->id, (int)swalk->executiontime, swalk->sender, nlencode(swalk->command));
	}

	if (iores < 0) {
		errprintf("I/O error while saving the checkpoint file: %s\n", strerror(errno));
		exit(1);
	}

	iores = fclose(fd);
	if (iores == EOF) {
		errprintf("I/O error while closing the checkpoint file: %s\n", strerror(errno));
		exit(1);
	}

	iores = rename(tempfn, checkpointfn);
	if (iores == -1) {
		errprintf("I/O error while renaming the checkpoint file: %s\n", strerror(errno));
		exit(1);
	}

	xfree(tempfn);
	dbgprintf("<- save_checkpoint\n");
}


/*
 * restore_color -- a checkpoint color name, as an index safe for colnames[].
 * parse_color() answers -1 for an unknown name and COL_CLIENT (99) for
 * "client"; colnames[] holds COL_COUNT+1 entries, so either would read past
 * its end on the next save. Anything that is not a status color reads as none.
 */
static int restore_color(char *name)
{
	int c = parse_color(name);

	return ((c >= 0) && (c <= NO_COLOR)) ? c : NO_COLOR;
}


void load_checkpoint(char *fn)
{
	FILE *fd;
	strbuffer_t *inbuf;
	char *item;
	int i, err;
	char hostip[IP_ADDR_STRLEN];
	xtreePos_t hosthandle, testhandle, originhandle;
	xymond_hostlist_t *hitem = NULL;
	testinfo_t *t = NULL;
	char *origin = NULL;
	xymond_log_t *ltail = NULL;
	char *originname, *hostname, *testname, *sender, *testflags, *statusmsg, *disablemsg, *ackmsg, *cookie;
	time_t logtime, lastchange, validtime, enabletime, acktime, cookieexpires, yellowstart, redstart;
	int color = COL_GREEN, oldcolor = COL_GREEN;
	int count = 0;

	fd = fopen(fn, "r");
	if (fd == NULL) {
		errprintf("Cannot access checkpoint file %s for restore\n", fn);
		return;
	}

	MEMDEFINE(hostip);

	inbuf = newstrbuffer(0);
	initfgets(fd);
	while (unlimfgets(inbuf, fd)) {
		originname = hostname = testname = sender = testflags = statusmsg = disablemsg = ackmsg = cookie = NULL;
		logtime = lastchange = validtime = enabletime = acktime = cookieexpires = yellowstart = redstart = 0;
		err = 0;

		if ((strncmp(STRBUF(inbuf), "@@XYMONDCHK-V1|.task.|", 22) == 0) || (strncmp(STRBUF(inbuf), "@@HOBBITDCHK-V1|.task.|", 23) == 0)) {
			scheduletask_t *newtask = (scheduletask_t *)calloc(1, sizeof(scheduletask_t));

			item = gettok(STRBUF(inbuf), "|\n"); i = 0;
			while (item && !err) {
				switch (i) {
				  case 0: break;
				  case 1: break;
				  case 2: newtask->id = atoi(item); break;
				  case 3: newtask->executiontime = (time_t) atoi(item); break;
				  case 4: newtask->sender = strdup(item); break;
				  case 5: nldecode(item); newtask->command = strdup(item); break;
				  default: break;
				}
				item = gettok(NULL, "|\n"); i++;
			}

			if (newtask->id && (newtask->executiontime > getcurrenttime(NULL)) && newtask->sender && newtask->command) {
				newtask->next = schedulehead;
				schedulehead = newtask;
			}
			else {
				if (newtask->sender) xfree(newtask->sender);
				if (newtask->command) xfree(newtask->command);
				xfree(newtask);
			}

			continue;
		}

		if ((strncmp(STRBUF(inbuf), "@@XYMONDCHK-V1|.acklist.|", 25) == 0) || (strncmp(STRBUF(inbuf), "@@HOBBITDCHK-V1|.acklist.|", 26) == 0)) {
			xymond_log_t *log = NULL;
			ackinfo_t *newack = (ackinfo_t *)calloc(1, sizeof(ackinfo_t));

			hitem = NULL;

			item = gettok(STRBUF(inbuf), "|\n"); i = 0;
			while (item) {

				switch (i) {
				  case 0: break;
				  case 1: break;
				  case 2: 
					hosthandle = xtreeFind(rbhosts, item); 
					hitem = xtreeData(rbhosts, hosthandle);
					break;
				  case 3: 
					testhandle = xtreeFind(rbtests, item);
					t = (testhandle == xtreeEnd(rbtests)) ? NULL : xtreeData(rbtests, testhandle);
					break;
				  case 4: newack->received = atoi(item); break;
				  case 5: newack->validuntil = atoi(item); break;
				  case 6: newack->cleartime = atoi(item); break;
				  case 7: newack->level = atoi(item); break;
				  case 8: newack->ackedby = strdup(item); break;
				  case 9: newack->msg = strdup(item); break;
				  default: break;
				}
				item = gettok(NULL, "|\n"); i++;
			}

			if (hitem && t) {
				for (log = hitem->logs; (log && (log->test != t)); log = log->next) ;
			}

			if (log && newack->msg) {
				newack->next = log->acklist;
				log->acklist = newack;
			}
			else {
				if (newack->ackedby) xfree(newack->ackedby);
				if (newack->msg) xfree(newack->msg);
				xfree(newack);
			}

			continue;
		}

		if (strncmp(STRBUF(inbuf), "@@XYMONDCHK-V1|.flapstate.|", 27) == 0) {
			xymond_log_t *log = NULL;
			int flapping = 0, oldflapcolor = NO_COLOR, currflapcolor = NO_COLOR;
			int pregapcolor = NO_COLOR, pregapvalidity = defaultvalidity;
			int gapreportedcolor = NO_COLOR;
			time_t pregaplastchange = 0, gapstart = 0;
			char *flapchangestr = NULL;

			hitem = NULL; t = NULL;

			item = gettok(STRBUF(inbuf), "|\n"); i = 0;
			while (item) {
				switch (i) {
				  case 0: break;
				  case 1: break;
				  case 2:
					hosthandle = xtreeFind(rbhosts, item);
					hitem = (hosthandle == xtreeEnd(rbhosts)) ? NULL : xtreeData(rbhosts, hosthandle);
					break;
				  case 3:
					testhandle = xtreeFind(rbtests, item);
					t = (testhandle == xtreeEnd(rbtests)) ? NULL : xtreeData(rbtests, testhandle);
					break;
				  case 4: flapping = atoi(item); break;
				  case 5: oldflapcolor = restore_color(item); break;
				  case 6: currflapcolor = restore_color(item); break;
				  case 7: pregapcolor = restore_color(item); break;
				  case 8: pregaplastchange = (time_t)strtol(item, NULL, 10); break;
				  case 9: {
					/* "<gapstart>[:<validity>]". The suffix is absent from
					 * checkpoints written before it existed; such a gap keeps
					 * defaultvalidity, exactly as it did then. */
					char *vp;
					gapstart = (time_t)strtol(item, &vp, 10);
					if (vp && (*vp == ':')) {
						pregapvalidity = atoi(vp+1);
						vp = strchr(vp+1, ':');
						if (vp) gapreportedcolor = restore_color(vp+1);
					}
					}
					break;
				  case 10: flapchangestr = item; break;
				  default: break;
				}
				item = gettok(NULL, "|\n"); i++;
			}

			if (hitem && t) {
				for (log = hitem->logs; (log && (log->test != t)); log = log->next) ;
			}

			if (log) {
				/*
				 * Both flap colors, or the first update after a restart
				 * compares a real color against the "none" they start as
				 * and records a status change that never happened.
				 */
				log->oldflapcolor = oldflapcolor;
				log->currflapcolor = currflapcolor;
				log->pregapcolor = pregapcolor;
				/* Only with a gap to belong to -- a suffix on a record whose
				 * gap field says none would otherwise publish, and stick,
				 * with no close to clear it. Absent from files written
				 * before the field existed: the reporter's last word as of
				 * the open was the pre-gap color. */
				log->gapreportedcolor = (pregapcolor == NO_COLOR) ? NO_COLOR :
							(gapreportedcolor != NO_COLOR) ? gapreportedcolor : pregapcolor;
				log->pregaplastchange = pregaplastchange;
				log->pregapvalidity = pregapvalidity;
				log->gapstart = gapstart;
				if (flapchangestr && (flapcount > 0) && log->flapchange) {
					char *fp = flapchangestr;
					int fi = 0;

					while (fp && (fi < flapcount)) {
						log->flapchange[fi++] = (time_t)strtol(fp, NULL, 10);
						fp = strchr(fp, ','); if (fp) fp++;
					}
				}

				/*
				 * The saved flag means "flapping when we checkpointed", not
				 * "flapping now" -- xymond may have been down for hours. Re-derive
				 * from the restored ring, the same test handle_status() runs,
				 * NOFLAP included: it may have been added while xymond was down,
				 * and without it the restored flag stood until the next status
				 * arrived - long enough for another checkpoint to save it again.
				 */
				log->flapping = (flapping && (flapcount > 0) && log->flapchange &&
						 ((getcurrenttime(NULL) - log->flapchange[flapcount-1]) < flapthreshold) &&
						 !isset_noflap(hostinfo(hitem->hostname), t->name, hitem->hostname));
			}

			continue;
		}

		if (strncmp(STRBUF(inbuf), "@@XYMONDCHK-V1|.prevchangecolor.|", 33) == 0) {
			xymond_log_t *log = NULL;
			int prevchangecolor = NO_COLOR;

			hitem = NULL; t = NULL;

			item = gettok(STRBUF(inbuf), "|\n"); i = 0;
			while (item) {
				switch (i) {
				  case 0: break;
				  case 1: break;
				  case 2:
					hosthandle = xtreeFind(rbhosts, item);
					hitem = (hosthandle == xtreeEnd(rbhosts)) ? NULL : xtreeData(rbhosts, hosthandle);
					break;
				  case 3:
					testhandle = xtreeFind(rbtests, item);
					t = (testhandle == xtreeEnd(rbtests)) ? NULL : xtreeData(rbtests, testhandle);
					break;
				  case 4: prevchangecolor = restore_color(item); break;
				  default: break;
				}
				item = gettok(NULL, "|\n"); i++;
			}

			if (hitem && t) {
				for (log = hitem->logs; (log && (log->test != t)); log = log->next) ;
			}
			if (log) log->prevchangecolor = prevchangecolor;

			continue;
		}

		if ((strncmp(STRBUF(inbuf), "@@XYMONDCHK-V1|.", 16) == 0) || (strncmp(STRBUF(inbuf), "@@HOBBITDCHK-V1|.", 17) == 0)) continue;

		item = gettok(STRBUF(inbuf), "|\n"); i = 0;
		while (item && !err) {
			switch (i) {
			  case 0: err = ((strcmp(item, "@@XYMONDCHK-V1") != 0) && (strcmp(item, "@@HOBBITDCHK-V1") != 0) && (strcmp(item, "@@BBGENDCHK-V1") != 0)); break;
			  case 1: originname = item; break;
			  case 2: if (strlen(item)) hostname = item; else err=1; break;
			  case 3: if (strlen(item)) testname = item; else err=1; break;
			  case 4: sender = item; break;
			  case 5: color = parse_color(item); if (color == -1) err = 1; break;
			  case 6: testflags = item; break;
			  case 7: oldcolor = parse_color(item); if (oldcolor == -1) oldcolor = NO_COLOR; break;
			  case 8: logtime = atoi(item); break;
			  case 9: lastchange = atoi(item); break;
			  case 10: validtime = atoi(item); break;
			  case 11: enabletime = atoi(item); break;
			  case 12: acktime = atoi(item); break;
			  case 13: cookie = item; break;
			  case 14: cookieexpires = atoi(item); break;
			  case 15: if (strlen(item)) statusmsg = item; else err=1; break;
			  case 16: disablemsg = item; break;
			  case 17: ackmsg = item; break;
			  case 18: redstart = atoi(item); break;
			  case 19: yellowstart = atoi(item); break;
			  default: err = 1;
			}

			item = gettok(NULL, "|\n"); i++;
		}

		if (i < 17) {
			errprintf("Too few fields in record - found %d, expected 17\n", i);
			err = 1;
		}

		if (err) continue;

		/* Only load hosts we know; they may have been dropped while we were offline */
		hostname = knownhost(hostname, hostip, ghosthandling);
		if (hostname == NULL) continue;

		/* Ignore the "client", "info" and "trends" data, since we generate on the fly now. */
		if (strcmp(testname, xgetenv("INFOCOLUMN")) == 0) continue;
		if (strcmp(testname, xgetenv("TRENDSCOLUMN")) == 0) continue;
		if (strcmp(testname, xgetenv("CLIENTCOLUMN")) == 0) continue;

		/* Rename the now-forgotten internal statuses */
		if (strcmp(hostname, xgetenv("MACHINEDOTS")) == 0) {
			if (strcmp(testname, "bbgen") == 0) testname = "xymongen";
			else if (strcmp(testname, "bbtest") == 0) testname = "xymonnet";
			else if (strcmp(testname, "hobbitd") == 0) testname = "xymond";
		}

		dbgprintf("Status: Host=%s, test=%s\n", hostname, testname); count++;

		hosthandle = xtreeFind(rbhosts, hostname);
		if (hosthandle == xtreeEnd(rbhosts)) {
			/* New host */
			hitem = create_hostlist_t(hostname, hostip);
			hostcount++;
		}
		else {
			hitem = xtreeData(rbhosts, hosthandle);
		}

		testhandle = xtreeFind(rbtests, testname);
		if (testhandle == xtreeEnd(rbtests)) {
			t = create_testinfo(testname);
		}
		else t = xtreeData(rbtests, testhandle);

		originhandle = xtreeFind(rborigins, originname);
		if (originhandle == xtreeEnd(rborigins)) {
			origin = strdup(originname);
			xtreeAdd(rborigins, origin, origin);
		}
		else origin = xtreeData(rborigins, originhandle);

		if (hitem->logs == NULL) {
			ltail = hitem->logs = (xymond_log_t *) calloc(1, sizeof(xymond_log_t));
		}
		else {
			ltail->next = (xymond_log_t *)calloc(1, sizeof(xymond_log_t));
			ltail = ltail->next;
		}

		if (strcmp(testname, xgetenv("PINGCOLUMN")) == 0) hitem->pinglog = ltail;

		/* Fixup validtime in case of ack'ed or disabled tests */
		if (validtime < acktime) validtime = acktime;
		if (validtime < enabletime) validtime = enabletime;

		ltail->test = t;
		ltail->host = hitem;
		ltail->origin = origin;
		ltail->color = color;
		ltail->oldcolor = oldcolor;
		ltail->activealert = (decide_alertstate(color) == A_ALERT);
		ltail->histsynced = 0;
		ltail->testflags = ( (testflags && strlen(testflags)) ? strdup(testflags) : NULL);
		strcpy(ltail->sender, sender);
		ltail->logtime = logtime;
		ltail->lastchange = lastchange;
		ltail->flapchange = (flapcount > 0) ? (time_t *)calloc(flapcount, sizeof(time_t)) : NULL;
		/*
		 * Seed the ring as get_hts() does: a checkpoint written before the ring
		 * existed carries no ".flapstate." record to fill it, and an all-zero
		 * ring costs one extra colour change before detection can trigger.
		 * A ".flapstate." record, when one follows, overwrites this.
		 */
		if (flapcount > 0) ltail->flapchange[0] = lastchange;
		/* The rest of the flap and hold-time state arrives in that record.
		 * prevchangecolor needs the default too: calloc leaves it 0, which is
		 * COL_GREEN, so a file written before the field existed would restore
		 * every test as "was green before". */
		ltail->pregapcolor = NO_COLOR;
		ltail->gapreportedcolor = NO_COLOR;
		ltail->lastreportedcolor = NO_COLOR;
		ltail->prevchangecolor = NO_COLOR;
		/* Not checkpointed: the test's next report sets its real validity,
		 * which arrives within one validity period by definition. */
		ltail->validity = defaultvalidity;
		/* Same default a fresh log gets from calloc, so flapinfo reads the
		 * same for a never-flapped test either side of a restart. */
		ltail->oldflapcolor = ltail->currflapcolor = COL_GREEN;
		ltail->validtime = validtime;
		ltail->enabletime = enabletime;
		if (ltail->enabletime == DISABLED_UNTIL_OK) ltail->validtime = INT_MAX;
		ltail->acktime = acktime;
		ltail->redstart = redstart;
		ltail->yellowstart = yellowstart;
		nldecode(statusmsg);
		ltail->message = strdup(statusmsg);
		ltail->msgsz = strlen(statusmsg)+1;

		if (disablemsg && strlen(disablemsg)) {
			nldecode(disablemsg);
			ltail->dismsg = strdup(disablemsg);
		}
		else 
			ltail->dismsg = NULL;

		if (ackmsg && strlen(ackmsg)) {
			nldecode(ackmsg);
			ltail->ackmsg = strdup(ackmsg);
		}
		else 
			ltail->ackmsg = NULL;

		if (cookie && *cookie) {
			ltail->cookie = strdup(cookie);
			ltail->cookieexpires = cookieexpires;
			xtreeAdd(rbcookies, ltail->cookie, ltail);
		}
		else {
			ltail->cookie = NULL;
			ltail->cookieexpires = 0;
		}

		ltail->metas = NULL;
		ltail->acklist = NULL;
		ltail->next = NULL;
	}

	fclose(fd);
	freestrbuffer(inbuf);
	dbgprintf("Loaded %d status logs\n", count);

	MEMDEFINE(hostip);
}


void check_purple_status(void)
{
	xtreePos_t hosthandle;
	xymond_hostlist_t *hwalk;
	xymond_log_t *lwalk;
	time_t now = getcurrenttime(NULL);

	dbgprintf("-> check_purple_status\n");
	for (hosthandle = xtreeFirst(rbhosts); (hosthandle != xtreeEnd(rbhosts)); hosthandle = xtreeNext(rbhosts, hosthandle)) {
		hwalk = xtreeData(rbhosts, hosthandle);

		lwalk = hwalk->logs;
		while (lwalk) {
			if (lwalk->validtime < now) {
				dbgprintf("Purple log from %s %s\n", hwalk->hostname, lwalk->test->name);
				if (hwalk->hosttype == H_SUMMARY) {
					/*
					 * A summary has gone stale. Drop it.
					 */
					xymond_log_t *tmp;

					if (lwalk == hwalk->logs) {
						tmp = hwalk->logs;
						hwalk->logs = lwalk->next;
						lwalk = lwalk->next;
					}
					else {
						for (tmp = hwalk->logs; (tmp->next != lwalk); tmp = tmp->next);
						tmp->next = lwalk->next;
						tmp = lwalk;
						lwalk = lwalk->next;
					}
					free_log_t(tmp);
				}
				else {
					char *cause;
					int newcolor = COL_PURPLE;
					void *hinfo = hostinfo(hwalk->hostname);

					/*
					 * See if this is a host where the "conn" test shows it is down.
					 * If yes, then go CLEAR, instead of PURPLE.
					 */
					if (hwalk->pinglog && hinfo && (xmh_item(hinfo, XMH_FLAG_NOCLEAR) == NULL)) {
						switch (hwalk->pinglog->color) {
						  case COL_RED:
						  case COL_YELLOW:
						  case COL_BLUE:
						  case COL_CLEAR: /* if the "route:" tag is involved */
							newcolor = COL_CLEAR;
							break;

						  default:
							newcolor = COL_PURPLE;
							break;
						}
					}

					/* Tests on dialup hosts go clear, not purple */
					if ((newcolor == COL_PURPLE) && hinfo && xmh_item(hinfo, XMH_FLAG_DIALUP)) {
						newcolor = COL_CLEAR;
					}

					cause = check_downtime(hwalk->hostname, lwalk->test->name);
					if (lwalk) lwalk->downtimeactive = (cause != NULL);
					if (cause) {
						newcolor = COL_BLUE;
						/* If the status is not disabled, use downcause as the disable text */
						if (!lwalk->dismsg) lwalk->dismsg = strdup(cause);                                         
					}

					handle_status(lwalk->message, "xymond",
						hwalk->hostname, lwalk->test->name, lwalk->grouplist, lwalk, newcolor, NULL, 0, 1);
					lwalk = lwalk->next;
				}
			}
			else {
				lwalk = lwalk->next;
			}
		}
	}
	dbgprintf("<- check_purple_status\n");
}

void sig_handler(int signum)
{
	switch (signum) {
	  case SIGCHLD:
		break;

	  case SIGALRM:
		gotalarm = 1;
		break;

	  case SIGTERM:
	  case SIGINT:
		running = 0;
		break;

	  case SIGHUP:
		reloadconfig = 1;
		dologswitch = 1;
		reloadtls = 1;
		break;

	  case SIGUSR1:
		nextcheckpoint = 0;
		break;
	}
}


/*
 * Release every channel this process has set up as master. A channel not set
 * up yet is still NULL, and close_channel() returns on NULL, so this is also
 * what a startup that failed partway uses: without it, the channels set up
 * before the failure keep their shared memory and semaphore sets until ipcrm
 * or a reboot, and on a host with few semaphore sets the next start fails too.
 */
static void close_channels(void)
{
	close_channel(statuschn, CHAN_MASTER);
	close_channel(stachgchn, CHAN_MASTER);
	close_channel(pagechn, CHAN_MASTER);
	close_channel(datachn, CHAN_MASTER);
	close_channel(noteschn, CHAN_MASTER);
	close_channel(enadischn, CHAN_MASTER);
	close_channel(clientchn, CHAN_MASTER);
	close_channel(clichgchn, CHAN_MASTER);
	close_channel(userchn, CHAN_MASTER);
}


/*
 * One listener per configured address: a server wants a chosen interface AND a
 * loopback, so its own client keeps reporting when the interface goes away.
 * Accepted connections live in connhead with their own fds, independent of
 * these.
 */
typedef struct xymond_listener_t {
	int fd;
	struct sockaddr_storage addr;	/* IPv4 or IPv6, with the port */
	int tls;			/* a --tls-listen address */
} xymond_listener_t;

static xymond_listener_t *listeners = NULL;
static int listener_count = 0;

static int maxconnections = 0;		/* Connections open at once, at most; see MAXCONNECTIONS_RESERVE */
static int conncount = 0;		/* Connections in the connhead list, dead ones included until purged */

/*
 * Refused connections are logged at most once a minute, so the log does not
 * become the next thing to flood: the first at once, then how many came
 * since, with the latest one's sender and reason. A count still held when the
 * minute is up is logged from the main loop, so a burst that stops is still
 * reported in full.
 */
typedef struct refusallog_t {
	time_t lastlog;
	int count;
	char detail[256];	/* "from SENDER: reason", of the latest refusal */
} refusallog_t;
static refusallog_t refused_limit, refused_idle;

static void refusal_flush(refusallog_t *r, time_t now)
{
	if (r->count && (now >= r->lastlog + 60)) {
		errprintf("Refused %d connection(s) %s\n", r->count, r->detail);
		r->lastlog = now;
		r->count = 0;
	}
}

/* The poll() array, grown to the connections of the pass; listeners take the first slots */
static struct pollfd *pollfds = NULL;
static int pollfds_size = 0;

/* select() semantics on a slot: an error or a hangup wakes a reader and a writer alike */
#define POLL_READY_R(idx) (((idx) >= 0) && (pollfds[idx].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)))
#define POLL_READY_W(idx) (((idx) >= 0) && (pollfds[idx].revents & (POLLOUT | POLLHUP | POLLERR | POLLNVAL)))

/* Append one descriptor to the poll() array, growing it when full; returns its slot */
static int pollfd_add(int count, int fd, short events)
{
	if (count >= pollfds_size) {
		int newsize = (pollfds_size ? 2 * pollfds_size : 64);
		struct pollfd *grown = (struct pollfd *)realloc(pollfds, newsize * sizeof(struct pollfd));

		if (!grown) {
			errprintf("Out of memory growing the poll() array to %d\n", newsize);
			return -1;
		}
		pollfds = grown;
		pollfds_size = newsize;
	}
	pollfds[count].fd = fd;
	pollfds[count].events = events;
	pollfds[count].revents = 0;
	return count;
}

/*
 * The connection limit: XYMOND_MAXCONNECTIONS when set, else the soft
 * descriptor limit less a reserve. A value the process cannot honour is
 * brought down to what it can, and one that is not a number above 0 gives
 * the default; both are logged. A tuning setting with a safe default must
 * not stop xymond, and with it the alerts that would report the mistake.
 */
static void set_maxconnections(void)
{
	struct rlimit rl;
	long ceiling = 1024;
	char *setting = xgetenv("XYMOND_MAXCONNECTIONS");

	if (getrlimit(RLIMIT_NOFILE, &rl) == 0) {
		/* Narrow rlim_cur (an unsigned rlim_t, possibly 64-bit) to the int
		   maxconnections ends as: above INT_MAX it would wrap negative and
		   refuse every connection, so cap it before the cast. */
		if (rl.rlim_cur == RLIM_INFINITY) ceiling = 65536;
		else if (rl.rlim_cur > (rlim_t)INT_MAX) ceiling = INT_MAX;
		else ceiling = (long)rl.rlim_cur;
	}
	ceiling -= MAXCONNECTIONS_RESERVE + listener_count;
	if (ceiling < 1) ceiling = 1;

	if (setting && *setting) {
		char *end;
		long wanted = strtol(setting, &end, 10);

		while (isspace((unsigned char)*end)) end++;
		if ((end == setting) || (*end != '\0') || (wanted < 1)) {
			errprintf("XYMOND_MAXCONNECTIONS is \"%s\", not a number of connections above 0: using the default, %ld\n",
				  setting, ceiling);
			wanted = ceiling;
		}
		else if (wanted > ceiling) {
			errprintf("XYMOND_MAXCONNECTIONS is %ld, but the descriptor limit leaves %ld: taking %ld\n", wanted, ceiling, ceiling);
			wanted = ceiling;
		}
		maxconnections = (int)wanted;
	}
	else {
		maxconnections = (int)ceiling;
	}

	dbgprintf("Taking at most %d connections at once\n", maxconnections);
}

/* True when a listener of this family already answers on its loopback --
   the wildcard, or 127.0.0.1 / ::1 named outright. Only that address counts:
   it is where local clients connect, and another 127.x address (Debian names
   the host 127.0.1.1) does not answer for it. Families are kept apart, as an
   IPv6 listener takes no IPv4 (IPV6_V6ONLY, add_listener()). A second socket
   over the wildcard is refused on Linux anyway. */
static int listeners_cover_loopback(int family)
{
	int i;

	for (i = 0; i < listener_count; i++) {
		if (listeners[i].addr.ss_family != family) continue;
		if (family == AF_INET) {
			unsigned long a = ntohl(((struct sockaddr_in *)&listeners[i].addr)->sin_addr.s_addr);

			if ((a == INADDR_ANY) || (a == INADDR_LOOPBACK)) return 1;
		}
		else {
			struct in6_addr *a6 = &((struct sockaddr_in6 *)&listeners[i].addr)->sin6_addr;

			if (IN6_IS_ADDR_UNSPECIFIED(a6) || IN6_IS_ADDR_LOOPBACK(a6)) return 1;
		}
	}

	return 0;
}

/* Bind and listen on one address, IPv4 or IPv6, port included. Returns 0,
   or -1 with the reason logged. */
static int add_listener(struct sockaddr_storage *addr, int listenq, int tls)
{
	xymond_listener_t *grown;
	int fd, opt = 1, port;
	socklen_t len;
	char text[IP_ADDR_STRLEN];

	if (addr->ss_family == AF_INET6) {
		len = sizeof(struct sockaddr_in6);
		port = ntohs(((struct sockaddr_in6 *)addr)->sin6_port);
	}
	else {
		len = sizeof(struct sockaddr_in);
		port = ntohs(((struct sockaddr_in *)addr)->sin_port);
	}
	sockaddr_text((struct sockaddr *)addr, text, sizeof(text));

	fd = socket(addr->ss_family, SOCK_STREAM, 0);
	if (fd == -1) {
		errprintf("Cannot create listen socket (%s)\n", strerror(errno));
		return -1;
	}
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
	/* An IPv6 listener takes IPv6 only, whatever the system default: IPv4
	   is what the IPv4 listeners are for, and a [::] socket that took it
	   too would collide with 0.0.0.0 on the same port. */
	if (addr->ss_family == AF_INET6) setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &opt, sizeof(opt));
	fcntl(fd, F_SETFL, O_NONBLOCK);

	if (bind(fd, (struct sockaddr *)addr, len) == -1) {
		/* "listen socket" kept: callers and people grep for it. */
		errprintf("Cannot bind to listen socket %s:%d (%s)\n", text, port, strerror(errno));
		close(fd);
		return -1;
	}
	if (listen(fd, listenq) == -1) {
		errprintf("Cannot listen on %s:%d (%s)\n", text, port, strerror(errno));
		close(fd);
		return -1;
	}

	grown = (xymond_listener_t *)realloc(listeners, (listener_count + 1) * sizeof(xymond_listener_t));
	if (grown == NULL) {
		errprintf("Out of memory adding a listener\n");
		close(fd);
		return -1;
	}
	listeners = grown;
	listeners[listener_count].fd = fd;
	memcpy(&listeners[listener_count].addr, addr, sizeof(*addr));
	listeners[listener_count].tls = tls;
	listener_count++;

	errprintf("Listening on %s:%d%s\n", text, port, (tls ? " for TLS" : ""));

	return 0;
}

/* One listener per entry of spec -- IP[:PORT] or [IPv6][:PORT], comma
   separated -- on listenport where an entry names no port. Returns 0, or -1
   with the reason logged. */
static int add_listeners(char *listenspec, int listenport, int listenq, int tls)
{
	char *spec = strdup(listenspec);
	char *entry, *saveptr = NULL;

	for (entry = strtok_r(spec, ",", &saveptr); entry; entry = strtok_r(NULL, ",", &saveptr)) {
		struct sockaddr_storage addr;
		int port = listenport;
		char *colon, *rbracket;

		while ((*entry == ' ') || (*entry == '\t')) entry++;
		if ((*entry == '[') && ((rbracket = strchr(entry, ']')) != NULL)) {
			/* [IPv6] or [IPv6]:PORT */
			*rbracket = '\0';
			if (*(rbracket+1) == ':') port = atoi(rbracket+2);
			entry++;
		}
		else {
			/* IPv4[:PORT]; a bare IPv6 address has more than one ':' and no port */
			colon = strchr(entry, ':');
			if (colon && (strchr(colon+1, ':') == NULL)) { *colon = '\0'; port = atoi(colon+1); }
		}

		/* Checked: an unnoticed failure left the address zero, and the
		   daemon listened on everything. */
		if (!text_sockaddr(entry, &addr)) {
			errprintf("Cannot parse listen address '%s' (expected IP[:PORT] or [IPv6][:PORT])\n", entry);
			xfree(spec);
			return -1;
		}
		if (addr.ss_family == AF_INET6)
			((struct sockaddr_in6 *)&addr)->sin6_port = htons(port);
		else
			((struct sockaddr_in *)&addr)->sin_port = htons(port);
		if (add_listener(&addr, listenq, tls) != 0) { xfree(spec); return -1; }
	}
	xfree(spec);

	return 0;
}

/*
 * Close the connections that timed out, or that have sent nothing within
 * IDLE_FIRSTBYTE, and free the closed ones. Run on every pass of the main
 * loop, and also when poll() times out: a server with no other traffic
 * must still drop a silent connection after IDLE_FIRSTBYTE, not when the
 * next client happens to wake it.
 *
 * The deadlines are on gettimer()'s monotonic clock, not the wall clock: a
 * step of the wall clock -- NTP, or a VM resynced by its host -- made every
 * silent connection look expired at once, or kept it past IDLE_FIRSTBYTE.
 */
static void conn_cleanup(conn_t **head, conn_t **tail)
{
	conn_t *cwalk, *tmp, *khead;
	time_t now;

	dbgprintf("Beginning conn_t cleanup\n");
	now = gettimer();
	khead = NULL; cwalk = (*head);
	while (cwalk) {
		/* Check for connections that timeout, or that sent nothing in time */
		if ((now > cwalk->timeout) ||
		    ((cwalk->doingwhat == RECEIVING) && !cwalk->heard && (now > cwalk->firstbyte))) {
			update_statistics("");
			cwalk->doingwhat = NOTALK;
			if (cwalk->sock >= 0) {
				shutdown(cwalk->sock, SHUT_RDWR);
				close(cwalk->sock);
				cwalk->sock = -1;
			}
		}

		/* Move dead connections to a purge-list */
		if ((cwalk == (*head)) && (cwalk->doingwhat == NOTALK)) {
			/* head of chain is dead */
			tmp = (*head);
			(*head) = (*head)->next;
			tmp->next = khead;
			khead = tmp;
			conncount--;

			cwalk = (*head);
		}
		else if (cwalk->next && (cwalk->next->doingwhat == NOTALK)) {
			tmp = cwalk->next;
			cwalk->next = tmp->next;
			tmp->next = khead;
			khead = tmp;
			conncount--;

			/* cwalk is unchanged */
		}
		else {
			cwalk = cwalk->next;
		}
	}
	if ((*head) == NULL) {
		(*tail) = NULL;
	}
	else {
		(*tail) = (*head);
		cwalk = (*head)->next;
		if (cwalk) {
			while (cwalk->next) cwalk = cwalk->next;
			(*tail) = cwalk;
		}
	}

	/* Purge the dead connections */
	while (khead) {
		tmp = khead;
		khead = khead->next;

		if (tmp->buf) xfree(tmp->buf);
		tls_free(tmp);
		xfree(tmp);
	}

	dbgprintf("conn_t cleanup complete\n");
}

int main(int argc, char *argv[])
{
	conn_t *connhead = NULL, *conntail=NULL;
	char *listenspec = "0.0.0.0";	/* comma-separated IP[:PORT] list */
	int listenport = 0;		/* the default port for entries without one */
	int want_loopback = 1;		/* keep a loopback listener unless told not to */
	char *tlslistenspec = NULL;	/* --tls-listen, as --listen */
	int checktls = 0;		/* --check-tls: load the TLS settings, report, exit */
	int tlslistenport = 0;
	char *hostsfn = NULL;
	char *restartfn = NULL;
	char *logfn = NULL;
	int checkpointinterval = 900;
	int do_purples = 1;
	time_t nextpurpleupdate;
	int lidx, accept_next = 0;
	int listenq = 512;
	int argi;
	struct timeval tv;
	struct timezone tz;
	int daemonize = 0;
	char *pidfile = NULL;
	struct sigaction sa;
	time_t conn_timeout = 30;
	char *envarea = NULL;
	int create_backfeedqueue = 0;

	MEMDEFINE(colnames);

	boottimer = gettimer();

	/* Create our trees */
	rbhosts = xtreeNew(strcasecmp);
	rbtests = xtreeNew(strcasecmp);
	rborigins = xtreeNew(strcasecmp);
	rbcookies = xtreeNew(strcasecmp);
	rbfilecache = xtreeNew(strcasecmp);
	rbghosts = xtreeNew(strcasecmp);
	rbmultisrc = xtreeNew(strcasecmp);
	rbsenders = xtreeNew(strcmp);

	/* For wildcard notify's */
	create_testinfo("*");

	colnames[COL_GREEN] = "green";
	colnames[COL_YELLOW] = "yellow";
	colnames[COL_RED] = "red";
	colnames[COL_CLEAR] = "clear";
	colnames[COL_BLUE] = "blue";
	colnames[COL_PURPLE] = "purple";
	colnames[NO_COLOR] = "none";
	gettimeofday(&tv, &tz);
	srandom(tv.tv_usec);

	defaultreddelay = xgetenv("DELAYRED"); if (defaultreddelay && (strlen(defaultreddelay) == 0)) defaultreddelay = NULL;
	defaultyellowdelay = xgetenv("DELAYYELLOW"); if (defaultyellowdelay && (strlen(defaultyellowdelay) == 0)) defaultyellowdelay = NULL;
	defaultcookietime = atoi(xgetenv("ACK_COOKIE_EXPIRATION"));

	/* Load alert config */
	alertcolors = colorset(xgetenv("ALERTCOLORS"), ((1 << COL_GREEN) | (1 << COL_BLUE)));
	okcolors = colorset(xgetenv("OKCOLORS"), (1 << COL_RED));

	for (argi=1; (argi < argc); argi++) {
		if (argnmatch(argv[argi], "--debug")) {
			debug = 1;
		}
		else if (argnmatch(argv[argi], "--listen=")) {
			/* Kept whole: one or more IP[:PORT], comma separated. Split
			   below, once the default port is known, so that an entry
			   without a port can inherit it. */
			listenspec = strdup(strchr(argv[argi], '=') + 1);
		}
		else if (argnmatch(argv[argi], "--tls-listen=")) {
			tlslistenspec = strdup(strchr(argv[argi], '=') + 1);
		}
		else if (strcmp(argv[argi], "--check-tls") == 0) {
			checktls = 1;
		}
		else if (strcmp(argv[argi], "--no-loopback") == 0) {
			want_loopback = 0;
		}
		else if (argnmatch(argv[argi], "--timeout=")) {
			char *p = strchr(argv[argi], '=') + 1;
			int newconn_timeout = atoi(p);
			if ((newconn_timeout < 5) || (newconn_timeout > 60)) 
				errprintf("--timeout must be between 5 and 60\n");
			else
				conn_timeout = newconn_timeout;
		}
		else if (argnmatch(argv[argi], "--hosts=")) {
			char *p = strchr(argv[argi], '=') + 1;
			hostsfn = strdup(p);
		}
		else if (argnmatch(argv[argi], "--checkpoint-file=")) {
			char *p = strchr(argv[argi], '=') + 1;
			checkpointfn = strdup(p);
		}
		else if (argnmatch(argv[argi], "--checkpoint-interval=")) {
			char *p = strchr(argv[argi], '=') + 1;
			checkpointinterval = atoi(p);
		}
		else if (argnmatch(argv[argi], "--restart=")) {
			char *p = strchr(argv[argi], '=') + 1;
			restartfn = strdup(p);
		}
		else if (argnmatch(argv[argi], "--ghosts=")) {
			char *p = strchr(argv[argi], '=') + 1;

			if (strcmp(p, "allow") == 0) ghosthandling = GH_ALLOW;
			else if (strcmp(p, "drop") == 0) ghosthandling = GH_IGNORE;
			else if (strcmp(p, "log") == 0) ghosthandling = GH_LOG;
			else if (strcmp(p, "match") == 0) ghosthandling = GH_MATCH;
		}
		else if (argnmatch(argv[argi], "--merge-clientlocal")) {
			set_clientlocal_mergemode(1);
		}
		else if (argnmatch(argv[argi], "--no-purple")) {
			do_purples = 0;
		}
		else if (argnmatch(argv[argi], "--lqueue=")) {
			char *p = strchr(argv[argi], '=') + 1;
			listenq = atoi(p);
		}
		else if (argnmatch(argv[argi], "--daemon")) {
			daemonize = 1;
		}
		else if (argnmatch(argv[argi], "--no-daemon")) {
			daemonize = 0;
		}
		else if (argnmatch(argv[argi], "--pidfile=")) {
			char *p = strchr(argv[argi], '=');
			pidfile = strdup(p+1);
		}
		else if (argnmatch(argv[argi], "--log=")) {
			char *p = strchr(argv[argi], '=');
			logfn = strdup(p+1);
		}
		else if (argnmatch(argv[argi], "--ack-log=")) {
			char *p = strchr(argv[argi], '=');
			ackinfologfn = strdup(p+1);
		}
		else if (argnmatch(argv[argi], "--maint-senders=")) {
			/* Who is allowed to send us "enable", "disable", "ack", "notes" messages */
			char *p = strchr(argv[argi], '=');
			maintsenders = getsenderlist(p+1);
		}
		else if (argnmatch(argv[argi], "--status-senders=")) {
			/* Who is allowed to send us "status", "combo", "summary", "data" messages */
			char *p = strchr(argv[argi], '=');
			statussenders = getsenderlist(p+1);
		}
		else if (argnmatch(argv[argi], "--admin-senders=")) {
			/* Who is allowed to send us "drop", "rename", "config", "query" messages */
			char *p = strchr(argv[argi], '=');
			adminsenders = getsenderlist(p+1);
		}
		else if (argnmatch(argv[argi], "--www-senders=")) {
			/* Who is allowed to send us "xymondboard", "xymondlog"  messages */
			char *p = strchr(argv[argi], '=');
			wwwsenders = getsenderlist(p+1);
		}
		else if (argnmatch(argv[argi], "--dbghost=")) {
			char *p = strchr(argv[argi], '=');
			dbghost = strdup(p+1);
		}
		else if (argnmatch(argv[argi], "--flap-seconds=")) {
			char *p = strchr(argv[argi], '=');
			flapthreshold = atoi(p+1);
		}
		else if (argnmatch(argv[argi], "--flap-count=")) {
			char *p = strchr(argv[argi], '=');
			flapcount = atoi(p+1);
			if (flapcount < 0) flapcount = 0;
		}
		else if (strcmp(argv[argi], "--ack-each-color") == 0) {
			ackeachcolor = 1;
		}
		else if (argnmatch(argv[argi], "--env=")) {
			char *p = strchr(argv[argi], '=');
			loadenv(p+1, envarea);
		}
		else if (argnmatch(argv[argi], "--area=")) {
			char *p = strchr(argv[argi], '=');
			envarea = strdup(p+1);
		}
		else if (argnmatch(argv[argi], "--trace=")) {
			char *p = strchr(argv[argi], '=');
			tracelist = getsenderlist(p+1);
		}
		else if (strcmp(argv[argi], "--trace-all") == 0) {
			traceall = 1;
		}
		else if (strcmp(argv[argi], "--ignore-traced") == 0) {
			ignoretraced = 1;
		}
		else if (strcmp(argv[argi], "--no-clientlog") == 0) {
			 clientsavemem = 0;
			 clientsavedisk = 0;
		}
		else if (argnmatch(argv[argi], "--store-clientlogs")) {
			int anypos = 0, anyneg = 0;
			char *val = strchr(argv[argi], '=');

			if (!val) {
				clientsavedisk = 1;
			}
			else {
				char *tok;

				val = strdup(val+1);
				tok = strtok(val, ",");
				while (tok) {
					testinfo_t *t;
					
					if (*tok == '!') {
						anyneg = 1;
						t = create_testinfo(tok+1);
						t->clientsave = 0;
					}
					else {
						anypos = 1;
						t = create_testinfo(tok);
						t->clientsave = 1;
					}

					tok = strtok(NULL, ",");
				}
				xfree(val);

				/* 
				 * If only positive testnames listed, let default
				 * be NOT to save, and vice versa.  If mixed, 
				 * warn about it.
				 */
				if (anypos && !anyneg) clientsavedisk = 0;
				else if (anyneg && !anypos) clientsavedisk = 1;
				else {
					errprintf("Mixed list of testnames for --store-clientlogs option, will only save listed tests.\n");
					clientsavedisk = 0;
				}

			}

			if (anypos || clientsavedisk) clientsavemem = 1;
		}
		else if (strcmp(argv[argi], "--no-download") == 0) {
			 allow_downloads = 0;
		}
		else if (strcmp(argv[argi], "--bfq") == 0) {
			 create_backfeedqueue = 1;
		}
		else if (strcmp(argv[argi], "--no-bfq") == 0) {
			 create_backfeedqueue = 0;
		}
		else if (argnmatch(argv[argi], "--help")) {
			printf("Options:\n");
			printf("\t--listen=IP:PORT              : The address the daemon listens on\n");
			printf("\t--tls-listen=IP:PORT          : An address the daemon takes TLS connections on\n");
			printf("\t--check-tls                   : Check the TLS settings as --tls-listen would load them, and exit\n");
			printf("\t--hosts=FILENAME              : The hosts.cfg file\n");
			printf("\t--ghosts=allow|drop|log       : How to handle unknown hosts\n");
			return 1;
		}
		else {
			errprintf("Unknown option '%s' - ignored\n", argv[argi]);
		}
	}

	if (xgetenv("HOSTSCFG") && (hostsfn == NULL)) {
		hostsfn = strdup(xgetenv("HOSTSCFG"));
	}

	if (xgetenv("STATUSLIFETIME")) {
		int n = atoi(xgetenv("STATUSLIFETIME"));
		if (n > 0) defaultvalidity = n;
	}

	/* Make sure we load hosts.cfg file, and not via the network from ourselves */
	hostsfn = (char *)realloc(hostsfn, strlen(hostsfn) + 2);
	memmove(hostsfn+1, hostsfn, strlen(hostsfn)+1);
	*hostsfn = '!';

	if (listenport == 0) {
		if (xgetenv("XYMONDPORT"))
			listenport = atoi(xgetenv("XYMONDPORT"));
		else
			listenport = 1984;
	}
	tlslistenport = atoi(xgetenv("XYMONDTLSPORT"));

	if (checktls) return check_tls();

	/* No TLS port without its certificate: a client asking for TLS must not
	   find a port that cannot give it. */
	if (tlslistenspec) {
#ifdef HAVE_OPENSSL
		tlsctx = tls_load();
		if (!tlsctx) return 1;
		/* The settings are logged below, once stderr is the log file. */
#else
		errprintf("--tls-listen: this xymond was built without OpenSSL\n");
		return 1;
#endif
	}

	if ((ghosthandling != GH_ALLOW) && (hostsfn == NULL)) {
		errprintf("No hosts.cfg file specified, required when using ghosthandling\n");
		exit(1);
	}

	errprintf("Loading hostnames\n");
	load_hostnames(hostsfn, NULL, get_fqdn());
	load_clientconfig();

	if (restartfn) {
		errprintf("Loading saved state\n");
		load_checkpoint(restartfn);
		xfree(restartfn);
	}

	nextcheckpoint = getcurrenttime(NULL) + checkpointinterval;
	nextpurpleupdate = getcurrenttime(NULL) + 600;	/* Wait 10 minutes the first time */
	last_stats_time = getcurrenttime(NULL);	/* delay sending of the first status report until we're fully running */


	/* Set up the listening sockets, one per address in --listen and --tls-listen. */
	if (add_listeners(listenspec, listenport, listenq, 0) != 0) return 1;
	if (tlslistenspec && (add_listeners(tlslistenspec, tlslistenport, listenq, 1) != 0)) return 1;

	/* Keep a loopback listener so the server's own client still reaches us.
	   On XYMONDPORT, not the port of a --listen entry: that is the port local
	   clients connect to (lib/sendmsg.c), and changing the port the outside
	   uses must not move it. Best-effort, unlike an address that was actually
	   asked for: failing to start over an extra we added ourselves would be
	   the worse failure. Logged either way. */
	if (want_loopback && !listeners_cover_loopback(AF_INET)) {
		struct sockaddr_storage lo;

		text_sockaddr("127.0.0.1", &lo);
		((struct sockaddr_in *)&lo)->sin_port = htons(listenport);
		if (add_listener(&lo, listenq, 0) != 0)
			errprintf("Continuing without a loopback listener; the client on this host must use a configured address\n");
	}
	/* And on ::1, for a local client that reaches the server by an IPv6
	   name or address. A host with no IPv6 at all has no ::1 to add: say so
	   quietly rather than as a failure -- the kernel refuses an AF_INET6
	   socket, the way xymonnet treats an unsupported family (contest.c) --
	   and warn only when IPv6 is there but ::1 could not be bound. */
	if (want_loopback && !listeners_cover_loopback(AF_INET6)) {
		int probe = socket(AF_INET6, SOCK_STREAM, 0);

		if ((probe == -1) && ((errno == EAFNOSUPPORT) || (errno == EPROTONOSUPPORT))) {
			dbgprintf("No IPv6 on this host; not adding a ::1 loopback listener\n");
		}
		else {
			struct sockaddr_storage lo;

			if (probe != -1) close(probe);
			text_sockaddr("::1", &lo);
			((struct sockaddr_in6 *)&lo)->sin6_port = htons(listenport);
			if (add_listener(&lo, listenq, 0) != 0)
				errprintf("Continuing without an IPv6 loopback listener (::1)\n");
		}
	}

	if (listener_count == 0) {
		errprintf("No listening address configured\n");
		return 1;
	}

	/* How many connections at once: a bad setting is logged and the default taken, not a reason to stop */
	set_maxconnections();

	/* Go daemon */
	if (daemonize) {
		pid_t childpid;

		/* Become a daemon */
		childpid = fork();
		if (childpid < 0) {
			/* Fork failed */
			errprintf("Could not fork\n");
			exit(1);
		}
		else if (childpid > 0) {
			/* Parent just exits */
			exit(0);
		}

		/* Child (daemon) continues here */
		setsid();
	}

	if (pidfile == NULL) {
		/* Setup a default pid-file: in the runtime directory, where the
		   shipped tasks.cfg puts it and where xymon.sh looks for it.
		   Bounded, XYMONRUNDIR being configured. */
		char fn[PATH_MAX];

		if (snprintf(fn, sizeof(fn), "%s/xymond.pid", xymon_rundir()) >= (int)sizeof(fn)) {
			errprintf("Default pidfile path does not fit under XYMONRUNDIR, no pidfile written\n");
		}
		else pidfile = strdup(fn);
	}

	/* Save PID, unless the default path did not fit (pidfile is NULL). */
	if (pidfile) {
		FILE *fd = fopen(pidfile, "w");
		if (fd) {
			if (fprintf(fd, "%lu\n", (unsigned long)getpid()) <= 0) {
				errprintf("Error writing PID file %s: %s\n", pidfile, strerror(errno));
			}
			fclose(fd);
		}
		else {
			errprintf("Cannot open PID file %s: %s\n", pidfile, strerror(errno));
		}
	}

	errprintf("Setting up signal handlers\n");
	setup_signalhandler("xymond");
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = sig_handler;
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGUSR1, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);
	sigaction(SIGCHLD, &sa, NULL);
	sigaction(SIGALRM, &sa, NULL);

	errprintf("Setting up xymond channels\n");
	statuschn = setup_channel(C_STATUS, CHAN_MASTER);
	if (statuschn == NULL) { errprintf("Cannot setup status channel\n"); close_channels(); return 1; }
	stachgchn = setup_channel(C_STACHG, CHAN_MASTER);
	if (stachgchn == NULL) { errprintf("Cannot setup stachg channel\n"); close_channels(); return 1; }
	pagechn   = setup_channel(C_PAGE, CHAN_MASTER);
	if (pagechn == NULL) { errprintf("Cannot setup page channel\n"); close_channels(); return 1; }
	datachn   = setup_channel(C_DATA, CHAN_MASTER);
	if (datachn == NULL) { errprintf("Cannot setup data channel\n"); close_channels(); return 1; }
	noteschn  = setup_channel(C_NOTES, CHAN_MASTER);
	if (noteschn == NULL) { errprintf("Cannot setup notes channel\n"); close_channels(); return 1; }
	enadischn  = setup_channel(C_ENADIS, CHAN_MASTER);
	if (enadischn == NULL) { errprintf("Cannot setup enadis channel\n"); close_channels(); return 1; }
	clientchn  = setup_channel(C_CLIENT, CHAN_MASTER);
	if (clientchn == NULL) { errprintf("Cannot setup client channel\n"); close_channels(); return 1; }
	clichgchn  = setup_channel(C_CLICHG, CHAN_MASTER);
	if (clichgchn == NULL) { errprintf("Cannot setup clichg channel\n"); close_channels(); return 1; }
	userchn  = setup_channel(C_USER, CHAN_MASTER);
	if (userchn == NULL) { errprintf("Cannot setup user channel\n"); close_channels(); return 1; }
	if (create_backfeedqueue) {
		backfeedqueue  = setup_feedback_queue(CHAN_MASTER);
		if (backfeedqueue == -1) { errprintf("Cannot setup backfeed-client channel\n"); close_channels(); return 1; }
		bf_bufsz = 1024*shbufsz(C_FEEDBACK_QUEUE);
		bf_buf = (char *)malloc(bf_bufsz);
	}

	errprintf("Setting up logfiles\n");
	setvbuf(stdout, NULL, _IONBF, 0);
	setvbuf(stderr, NULL, _IONBF, 0);

	if (!logfn && getenv("XYMONLAUNCH_LOGFILENAME")) {
		/* No log file on the command line, but our STDOUT is already */
		/* being piped somewhere. Record this for when it's time to re-open on rotation */
		logfn = xgetenv("XYMONLAUNCH_LOGFILENAME");
		dbgprintf("xymond: Already logging out to %s, per xymonlaunch\n", logfn);
	}

	reopen_file("/dev/null", "r", stdin);
	if (logfn) {
		reopen_file(logfn, "a", stdout);
		reopen_file(logfn, "a", stderr);
	}

	/* Warn about web-unreachable canonical hostnames only now that stderr
	 * points at the log, so startup warnings land there and not just on the
	 * launching terminal -- matching the reload path. */
	warn_unreachable_hostnames();

#ifdef HAVE_OPENSSL
	/* Loaded above, before the listeners; logged here, as the reload path
	 * logs it, so the line is in the --log file and not in whatever stderr
	 * xymond was started with. */
	if (tlsctx) tls_log_settings("loaded");
#endif

	if (ackinfologfn) {
		ackinfologfd = fopen(ackinfologfn, "a");
		if (ackinfologfd == NULL) {
			errprintf("Cannot open ack logfile %s: %s\n", ackinfologfn, strerror(errno));
		}
	}

	if (dbghost) {
		char fname[PATH_MAX];

		snprintf(fname, sizeof(fname), "%s/xymond.dbg", xgetenv("XYMONTMP"));
		dbgfd = fopen(fname, "a");
		if (dbgfd == NULL) errprintf("Cannot open debug file %s: %s\n", fname, strerror(errno));
	}

	errprintf("Setup complete\n");
	do {
		/*
		 * The endless loop.
		 *
		 * First attend to the housekeeping chores:
		 * - send out our heartbeat signal;
		 * - pick up children to avoid zombies;
		 * - rotate logs, if we have been asked to;
		 * - re-load the hosts.cfg configuration if needed;
		 * - check for stale status-logs that must go purple;
		 * - inject our own statistics message.
		 * - save the checkpoint file;
		 *
		 * Then do the network I/O.
		 */
		int npoll, n;
		conn_t *cwalk;
		time_t now = getcurrenttime(NULL);
		int childstat;
		int backfeeddata;

		/* Pickup any finished child processes to avoid zombies */
		while (wait3(&childstat, WNOHANG, NULL) > 0) ;

		if (logfn && dologswitch) {
			reopen_file(logfn, "a", stdout);
			reopen_file(logfn, "a", stderr);
			if (ackinfologfd) reopen_file(ackinfologfn, "a", ackinfologfd);
			dologswitch = 0;
			posttoall("logrotate");
		}

		if (reloadtls) {
			reloadtls = 0;
			tls_reload();
		}

		if (reloadconfig && hostsfn) {
			xtreePos_t hosthandle;
			int loadresult;

			reloadconfig = 0;
			loadresult = load_hostnames(hostsfn, NULL, get_fqdn());

			if (loadresult == 0) {
				warn_unreachable_hostnames();

				/* Scan our list of hosts and weed out those we do not know about any more */
				hosthandle = xtreeFirst(rbhosts);
				while (hosthandle != xtreeEnd(rbhosts)) {
					xymond_hostlist_t *hwalk;

					hwalk = xtreeData(rbhosts, hosthandle);

					if (hwalk->hosttype == H_SUMMARY) {
						/* Leave the summaries as-is */
						hosthandle = xtreeNext(rbhosts, hosthandle);
					}
					else if (hostinfo(hwalk->hostname) == NULL) {
						/* Remove all state info about this host. This will NOT remove files. */
						handle_dropnrename(CMD_DROPSTATE, "xymond", hwalk->hostname, NULL, NULL);

						/* Must restart tree-walk after deleting node from the tree */
						hosthandle = xtreeFirst(rbhosts);
					}
					else {
						hosthandle = xtreeNext(rbhosts, hosthandle);
					}
				}

				posttoall("reload");
			}

			load_clientconfig();
		}

		if (do_purples && (now >= nextpurpleupdate)) {
			nextpurpleupdate = getcurrenttime(NULL) + purplecheckinterval;
			check_purple_status();
		}

		/* Refusals held back since the last log line, once their minute is up */
		refusal_flush(&refused_limit, now);
		refusal_flush(&refused_idle, now);

		if ((last_stats_time + statsinterval) <= now) {
			char *buf;
			xymond_hostlist_t *h;
			testinfo_t *t;
			xymond_log_t *log;
			int color;

			buf = generate_stats();
			get_hts(buf, "xymond", "", &h, &t, NULL, &log, &color, NULL, NULL, 1, 1);
			if (!h || !t || !log) {
				errprintf("xymond servername MACHINE='%s' not listed in hosts.cfg, dropping xymond status\n",
					  xgetenv("MACHINE"));
			}
			else {
				handle_status(buf, "xymond", h->hostname, t->name, NULL, log, color, NULL, 0, 0);
			}
			last_stats_time = now;
			flush_errbuf();
		}

		if (now > nextcheckpoint) {
			pid_t childpid;

			reloadconfig = 1;
			nextcheckpoint = now + checkpointinterval;
			childpid = fork();
			if (childpid == -1) {
				errprintf("Could not fork checkpoint child:%s\n", strerror(errno));
			}
			else if (childpid == 0) {
				save_checkpoint();
				exit(0);
			}
		}

		backfeeddata = (backfeedqueue >= 0);
		while (backfeeddata) {
			ssize_t sz;
			conn_t msg;

			sz = msgrcv(backfeedqueue, bf_buf, bf_bufsz, 0, (IPC_NOWAIT | MSG_NOERROR));
			backfeeddata = (sz > 0);

			if (backfeeddata) {
				backfeedcount++;

				memset(&msg, 0, sizeof(msg));
				msg.buf = bf_buf;
				msg.bufsz = msg.buflen = sz;
				msg.bufp = msg.buf + msg.buflen;
				msg.doingwhat = RECEIVING;
				msg.timeout = gettimer() + 10;
				msg.next = NULL;
				msg.sock = -1;
				text_sockaddr("0.0.0.0", &msg.addr);	/* the backfeed mark, see oksender_addr() */

				do_message(&msg, "");
				*bf_buf = '\0';
			}
		}

		/*
		 * Prepare for the network I/O: the poll() array, listeners first
		 * (so listener li is slot li), then every connection that waits
		 * for something. poll() takes any number of descriptors; what
		 * bounds the connections is maxconnections, at accept().
		 */
		npoll = 0;
		for (lidx = 0; lidx < listener_count; lidx++) {
			if (pollfd_add(npoll, listeners[lidx].fd, POLLIN) < 0) break;
			npoll++;
		}

		for (cwalk = connhead; (cwalk); cwalk = cwalk->next) {
			short events = 0;

			cwalk->pollidx = -1;
			switch (cwalk->doingwhat) {
				case RECEIVING:
					/* TLS may have to write to go on reading, and read to go on writing */
					events = (tls_wants(cwalk, TLSWANT_WRITE) ? POLLOUT : POLLIN);
					break;
				case RESPONDING:
					events = (tls_wants(cwalk, TLSWANT_READ) ? POLLIN : POLLOUT);
					break;
			}
			if (events && (pollfd_add(npoll, cwalk->sock, events) >= 0)) cwalk->pollidx = npoll++;
		}

		/*
		 * Do the poll() with a static 50 ms timeout.
		 * This is long enough that we will suspend activity for
		 * some time if there's nothing to do, but short enough for
		 * us to attend to the housekeeping stuff without undue delay.
		 */
		n = poll(pollfds, npoll, 50);
		if (n <= 0) {
			if ((errno == EINTR) || (n == 0)) {
				/*
				 * Interrupted or a timeout happened. Nothing is ready, so
				 * the poll() results say nothing the rest of the loop
				 * could use -- but the connection timeouts still run, once
				 * a second, or a silent connection would outlive its
				 * IDLE_FIRSTBYTE on a server with no other traffic.
				 *
				 * A second of gettimer()'s clock, the one conn_cleanup()
				 * compares the deadlines on: counted on the wall clock,
				 * the check came up to a second after a deadline had
				 * passed, and not at all while that clock stood still.
				 */
				static time_t lastcleanup = 0;
				time_t tnow = gettimer();

				if (tnow != lastcleanup) {
					lastcleanup = tnow;
					conn_cleanup(&connhead, &conntail);
				}
				continue;
			}
			else {
				errprintf("Fatal error in poll: %s\n", strerror(errno));
				break;
			}
		}

		/*
		 * Now do the actual data exchange over the net.
		 */
		for (cwalk = connhead; (cwalk); cwalk = cwalk->next) {
			switch (cwalk->doingwhat) {
			  case RECEIVING:
				/* It has now been through a read pass: from here it can count as silent */
				cwalk->readpass = 1;
				/*
				 * Note that it has sent something, before any reading:
				 * a message arriving, or a TLS handshake that never
				 * reaches the buffer -- buflen alone would count a TLS
				 * client as silent until its handshake ends.
				 */
				if (!cwalk->heard && POLL_READY_R(cwalk->pollidx)) {
					char peek;

					if (recv(cwalk->sock, &peek, 1, MSG_PEEK) > 0) cwalk->heard = 1;
				}
#ifdef HAVE_OPENSSL
				if (cwalk->ssl) {
					if (!POLL_READY_R(cwalk->pollidx) && !POLL_READY_W(cwalk->pollidx)) break;
					if (tls_receive(cwalk) == 1) do_message(cwalk, "");
					break;
				}
#endif
				if (POLL_READY_R(cwalk->pollidx)) {
					if ((n == -1) && (errno == EAGAIN)) break; /* Do nothing */

					n = read(cwalk->sock, cwalk->bufp, (cwalk->bufsz - cwalk->buflen - 1));
					if (n <= 0) {
						/* End of input data on this connection */
						*(cwalk->bufp) = '\0';

						/* FIXME - need to set origin here */
						do_message(cwalk, "");
					}
					else {
						/* Add data to the input buffer - within reason ... */
						cwalk->bufp += n;
						cwalk->buflen += n;
						*(cwalk->bufp) = '\0';
						inbuf_room(cwalk);
					}
				}
				break;

			  case RESPONDING:
#ifdef HAVE_OPENSSL
				if (cwalk->ssl) {
					if (!POLL_READY_R(cwalk->pollidx) && !POLL_READY_W(cwalk->pollidx)) break;
					if (tls_respond(cwalk)) {
						tls_close(cwalk);
						shutdown(cwalk->sock, SHUT_WR);
						close(cwalk->sock);
						cwalk->sock = -1;
						cwalk->doingwhat = NOTALK;
					}
					break;
				}
#endif
				if (POLL_READY_W(cwalk->pollidx)) {
					n = write(cwalk->sock, cwalk->bufp, cwalk->buflen);

					if ((n == -1) && (errno == EAGAIN)) break; /* Do nothing */

					if (n < 0) {
						cwalk->buflen = 0;
					}
					else {
						cwalk->bufp += n;
						cwalk->buflen -= n;
					}

					if (cwalk->buflen == 0) {
						shutdown(cwalk->sock, SHUT_WR);
						close(cwalk->sock); 
						cwalk->sock = -1; 
						cwalk->doingwhat = NOTALK;
					}
				}
				break;
			}
		}

		/* Any scheduled tasks that need attending to? */
		{
			scheduletask_t *swalk, *sprev;

			swalk = schedulehead; sprev = NULL;
			while (swalk) {
				if (swalk->executiontime <= now) {
					scheduletask_t *runtask = swalk;
					conn_t task;

					/* Unlink the entry */
					if (sprev == NULL) 
						schedulehead = swalk->next;
					else
						sprev->next = swalk->next;
					swalk = swalk->next;

					memset(&task, 0, sizeof(task));
					task.sock = -1;
					task.doingwhat = NOTALK;
					/* An unreadable sender would be left 0.0.0.0, the backfeed's
					   trusted mark: give it an address no list can contain. */
					if (!text_sockaddr(runtask->sender, &task.addr)) task.addr.ss_family = AF_UNSPEC;
					task.buf = task.bufp = runtask->command;
					task.buflen = strlen(runtask->command); task.bufsz = task.buflen+1;
					do_message(&task, "");

					errprintf("Ran scheduled task %d from %s: %s\n", 
						  runtask->id, runtask->sender, runtask->command);
					xfree(runtask->sender); xfree(runtask->command); xfree(runtask);
				}
				else {
					sprev = swalk;
					swalk = swalk->next;
				}
			}
		}

		/* Clean up conn structs that are no longer used */
		conn_cleanup(&connhead, &conntail);

		/* Take new connections from whichever listener is ready, resuming
		   where the last scan stopped so a busy address cannot starve the
		   others. */
		for (lidx = 0; lidx < listener_count; lidx++) {
			struct sockaddr_storage addr;
			socklen_t addrsz = sizeof(addr);
			int sock, taken, idleall, idlemine;
			int li = (accept_next + lidx) % listener_count;

			/* li >= npoll: not added this pass, so its revents are stale */
			if ((li >= npoll) || !POLL_READY_R(li)) continue;

			dbgprintf("Picking up new connections\n");

			accept_next = (li + 1) % listener_count;

			/*
			 * Take every connection that is waiting, not one per pass: a
			 * burst larger than the listen queue (128 on OpenBSD) has the
			 * kernel drop the next SYN, which the client resends only after
			 * 1 s (Linux) to 6 s (OpenBSD). ACCEPT_PER_PASS bounds it, so a
			 * flood cannot keep the loop away from the clients it has.
			 */
			for (taken = 0; taken < ACCEPT_PER_PASS; taken++) {
				addrsz = sizeof(addr);
				sock = accept(listeners[li].fd, (struct sockaddr *)&addr, &addrsz);
				if (sock < 0) break;	/* EAGAIN: nothing more waiting, or an error */

				/* The connection limit: refused at the door, logged at most once a minute */
				if (conncount >= maxconnections) {
					char text[IP_ADDR_STRLEN];

					refused_limit.count++;
					snprintf(refused_limit.detail, sizeof(refused_limit.detail),
						 "from %s: %d connections are open, the limit (XYMOND_MAXCONNECTIONS)",
						 sockaddr_text((struct sockaddr *)&addr, text, sizeof(text)), conncount);
					refusal_flush(&refused_limit, now);
					close(sock);
					continue;
				}

				/* The cap on silent connections, for each connection taken */
				idlemine = idle_from(connhead, (struct sockaddr *)&addr, &idleall);
				if ((idleall >= IDLE_PRESSURE) && (idlemine >= IDLE_PER_SENDER)) {
					char text[IP_ADDR_STRLEN];

					refused_idle.count++;
					snprintf(refused_idle.detail, sizeof(refused_idle.detail),
						 "from %s: %d open connections have sent nothing yet, %d of them from it",
						 sockaddr_text((struct sockaddr *)&addr, text, sizeof(text)), idleall, idlemine);
					refusal_flush(&refused_idle, now);
					close(sock);
					continue;
				}

				/* Make sure our sockets are non-blocking */
				fcntl(sock, F_SETFL, O_NONBLOCK);

				if (connhead == NULL) {
					connhead = conntail = (conn_t *)malloc(sizeof(conn_t));
				}
				else {
					conntail->next = (conn_t *)malloc(sizeof(conn_t));
					conntail = conntail->next;
				}

				conntail->sock = sock;
				memcpy(&conntail->addr, &addr, sizeof(conntail->addr));
				conntail->doingwhat = RECEIVING;
				conntail->bufsz = XYMON_INBUF_INITIAL;
				conntail->buf = (unsigned char *)malloc(conntail->bufsz);
				conntail->bufp = conntail->buf;
				conntail->buflen = 0;
				/* On conn_cleanup()'s clock, not the wall clock */
				conntail->timeout = gettimer() + conn_timeout;
				conntail->firstbyte = gettimer() + IDLE_FIRSTBYTE;
				conntail->heard = 0;
				conntail->readpass = 0;
				conntail->pollidx = -1;
				conntail->next = NULL;
				conncount++;
#ifdef HAVE_OPENSSL
				conntail->ssl = NULL;
				if (listeners[li].tls && !tls_start(conntail)) {
					close(sock);
					conntail->sock = -1;
					conntail->doingwhat = NOTALK;
				}
#endif
			}
		}
	} while (running);

	/* Tell the workers we to shutdown also */
	running = 1;   /* Kludge, but it's the only way to get posttochannel to do something. */
	posttoall("shutdown");
	running = 0;

	/* Close the channels */
	close_channels();

	if (backfeedqueue >= 0) close_feedback_queue(backfeedqueue, CHAN_MASTER);
	if (bf_buf) xfree(bf_buf);

	save_checkpoint();
	/* pidfile is NULL when the default path did not fit. */
	if (pidfile) unlink(pidfile);

	if (dbgfd) fclose(dbgfd);

	MEMUNDEFINE(colnames);

	return 0;
}

