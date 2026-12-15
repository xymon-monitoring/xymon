/* -*- mode:C; tab-width:8; intent-tabs-mode:1; c-basic-offset:8  -*- */
/*----------------------------------------------------------------------------*/
/* Xymon application launcher.                                                */
/*                                                                            */
/* This is used to launch various parts of the Xymon system. Some programs    */
/* start up once and keep running, other must run at various intervals.       */
/*                                                                            */
/* Copyright (C) 2004-2011 Henrik Storner <henrik@hswn.dk>                    */
/* "CMD +/-" code and enable/disable enhancement by Martin Sperl 2010-2011    */
/*                                                                            */
/* This program is released under the GNU General Public License (GPL),       */
/* version 2. See the file "COPYING" for details.                             */
/*                                                                            */
/*----------------------------------------------------------------------------*/

static char rcsid[] = "$Id$";

#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <errno.h>
#include <ctype.h>
#include <regex.h>

#include "libxymon.h"

#include <signal.h>

/*
 * config file format:
 *
 * [xymond]
 * 	CMD xymond --no-daemon
 * 	LOGFILE /var/log/xymond.log
 *
 * [xymongen]
 * 	CMD xymongen
 * 	INTERVAL 5m
 */

#define MAX_FAILS 5
#define FAIL_DELAY 600
#define DELAY 5
/* Seconds a stop waits for the tasks to exit: well inside systemd's
   default TimeoutStopSec of 90 seconds. */
#define STOPWAIT 30

typedef struct grouplist_t {
	char *groupname;
	int currentuse, maxuse;
	struct grouplist_t *next;
} grouplist_t;

typedef struct tasklist_t {
	char *key;
	int disabled;
	grouplist_t *group;
	char *cmd;
	int interval, maxruntime;
	char *logfile;
	char *pidfile;
	char *envfile, *envarea, *onhostptn;
	pid_t pid;
	time_t laststart;
	int sendhup;
	int exitcode;
	int delay;
	int faildelay;
	int failcount;
	int onhold;	/* held back by FAILDELAY, and said so */
	int cfload;	/* Used while reloading a configuration */
	int beingkilled;
	int owngroup;	/* started as the leader of a process group of its own */
	char *cronstr; /* pointer to cron string */
	void *crondate; /* pointer to cron date-time structure */
	int cronmin;	/* minute value of the last successful cron execution attempt */
	struct tasklist_t *depends;
	struct tasklist_t *next;
	struct tasklist_t *copy;
} tasklist_t;
tasklist_t *taskhead = NULL;
tasklist_t *tasktail = NULL;
grouplist_t *grouphead = NULL;

/*
 * What a periodic task left running after it exited. Such a task is started
 * as the leader of its own process group, so anything it detached -- the
 * client's five-minute vmstat -- is still in that group, and can be ended
 * when the launcher stops. Without this nothing would: it is no child of
 * ours, and no task either.
 *
 * Only periodic tasks, because a group is signalled as a whole. A task that
 * stays up -- xymond, a channel -- is signalled alone, as it always was, and
 * ends its own children once they have written what they hold.
 *
 * A group id is the pid its leader had, and the system does not hand that
 * number out again while the group has a member. Once it is empty the number
 * is free, so an entry is dropped as soon as its group is seen empty.
 */
typedef struct leftover_t {
	pid_t pgid;
	struct leftover_t *next;
} leftover_t;
static leftover_t *leftovers = NULL;

/* A task that runs and exits, on an interval or a cron line: not one the
   launcher keeps up. */
static int periodic(tasklist_t *t)
{
	return ((t->interval > 0) || (t->crondate != NULL));
}

/* ESRCH is the only answer that says the group is empty. */
static int group_has_members(pid_t pgid)
{
	return ((kill(-pgid, 0) == 0) || (errno != ESRCH));
}

static void leftover_add(pid_t pgid)
{
	leftover_t *l = (leftover_t *)calloc(1, sizeof(leftover_t));

	if (!l) return;
	l->pgid = pgid;
	l->next = leftovers;
	leftovers = l;
}

static void leftovers_drop_empty(void)
{
	leftover_t **lp = &leftovers;

	while (*lp) {
		if (!group_has_members((*lp)->pgid)) {
			leftover_t *gone = *lp;
			*lp = gone->next;
			xfree(gone);
		}
		else lp = &(*lp)->next;
	}
}

volatile time_t nextcfgload = 0;
volatile int running = 1;
volatile int dologswitch = 0;
volatile int forcereload=0;

# define xfreenull(k) { if (k) { xfree(k); k=NULL;} }
# define xfreeassign(k,p) { if (k) { xfree(k); } k=p; }
# define xfreedup(k,p) { if (k) { xfree(k); } k=strdup(p); }

/* Release what a re-read parsed into a task, leaving its key and its place in
   the list alone. */
static void free_task_config(tasklist_t *t)
{
	xfreenull(t->cmd);
	xfreenull(t->logfile);
	xfreenull(t->pidfile);
	xfreenull(t->envfile);
	xfreenull(t->envarea);
	xfreenull(t->onhostptn);
	xfreenull(t->cronstr);
	if (t->crondate) { crondatefree(t->crondate); t->crondate = NULL; }
}

/*
 * Put a task back the way it was before the re-read cleared it. Nothing was
 * lost on the way: the clearing loop NULLs the fields before parsing, so
 * xfreedup() only ever replaced a NULL. Field by field rather than a memcpy,
 * whose blanked next/copy pointers would cut the task out of the list.
 */
static void restore_task(tasklist_t *twalk)
{
	tasklist_t *saved = twalk->copy;

	free_task_config(twalk);

	twalk->disabled   = saved->disabled;
	twalk->cmd        = saved->cmd;
	twalk->interval   = saved->interval;
	twalk->maxruntime = saved->maxruntime;
	twalk->delay      = saved->delay;
	twalk->faildelay  = saved->faildelay;
	twalk->group      = saved->group;
	twalk->logfile    = saved->logfile;
	twalk->pidfile    = saved->pidfile;
	twalk->sendhup    = saved->sendhup;
	twalk->envfile    = saved->envfile;
	twalk->envarea    = saved->envarea;
	twalk->onhostptn  = saved->onhostptn;
	twalk->cronstr    = saved->cronstr;
	twalk->crondate   = saved->crondate;
	twalk->depends    = saved->depends;

	twalk->cfload = 0;
	xfreenull(twalk->copy);
}

void load_config(char *conffn)
{
	static void *configfiles = NULL;
	tasklist_t *twalk, *curtask = NULL;
	FILE *fd;
	strbuffer_t *inbuf;
	char *p;
	char myhostname[256];
	/* Nothing is running yet on the first load, so there is nothing to protect
	   and an incomplete read is handled differently - see below. */
	int firstload = (taskhead == NULL);
	int incomplete = 0;
	grouplist_t *groupmark;

	/* First check if there were no modifications at all */
	if (configfiles) {
	        if (!stackfmodified(configfiles) && (!forcereload)) {
			dbgprintf("No files modified, skipping reload of %s\n", conffn);
			return;
		}
		else {
			stackfclist(&configfiles);
			configfiles = NULL;
		}
	}

	errprintf("Loading tasklist configuration from %s\n", conffn);

	if (gethostname(myhostname, sizeof(myhostname)) != 0) {
		errprintf("Cannot get the local hostname, using 'localhost' (error: %s)\n", strerror(errno));
		strcpy(myhostname, "localhost");
	}

	/*
	 * Open the file before touching the task list. The clearing below throws
	 * away every task's settings so that the re-read can detect what changed;
	 * doing that first and then bailing out here left every task with a NULL
	 * cmd and no way back, so each task crashed as soon as it was restarted.
	 */
	fd = stackfopen(conffn, "r", &configfiles);
	if (fd == NULL) {
		errprintf("Cannot open configuration file %s: %s\n", conffn, strerror(errno));
		return;
	}

	/* The cfload flag: -1=delete task, 0=old task unchanged, 1=new/changed task */
	/*
	 * The group list is global and outlives the read, so the rollback has to
	 * put it back too: a refused config that declared a group left it behind
	 * with its own limit, and a later valid declaration of the same name
	 * finds the existing entry instead of creating one (@SoundGoof).
	 */
	groupmark = grouphead;

	for (twalk = taskhead; (twalk); twalk = twalk->next) {
		twalk->cfload = -1;
		/* The group is cleared below, with the other settings and *after* the
		   copy: cleared first, the copy held a NULL and a refused read gave
		   every task back without its group - no limit applied to it, and no
		   decrement when it exits. */
		/* Create a copy, but retain the settings and pointers are the same */
		twalk->copy = xmalloc(sizeof(tasklist_t));
		memcpy(twalk->copy,twalk,sizeof(tasklist_t));
		/* These should get cleared */
		twalk->copy->next = NULL;
		twalk->copy->copy = NULL;
		/* And clean the values of all others, so that we really can detect a difference */
		twalk->disabled = 0;
		twalk->cmd = NULL;
		twalk->interval = 0;
		twalk->maxruntime = 0;
		/* To their defaults, not to zero: for these two the absence of the
		   keyword means "the default", where for the others it means "off". */
		twalk->delay = DELAY;
		twalk->faildelay = FAIL_DELAY;
		twalk->group = NULL;
		twalk->logfile = NULL;
		twalk->pidfile = NULL;
		twalk->sendhup = 0;
		twalk->envfile = NULL;
		twalk->envarea = NULL;
		twalk->onhostptn = NULL;
		twalk->cronstr = NULL;
		twalk->crondate = NULL;
		twalk->depends = NULL;
	}

	inbuf = newstrbuffer(0);
	while (stackfgets(inbuf, NULL)) {
		sanitize_input(inbuf, 1, 0); if (STRBUFLEN(inbuf) == 0) continue;

		p = STRBUF(inbuf);
		if (*p == '[') {
			/* New task */
			char *endp;
			/* get name */
			p++; endp = strchr(p, ']');
			if (endp == NULL) continue;
			*endp = '\0';

			/* try to find the task */
			for (twalk = taskhead; (twalk && (strcmp(twalk->key, p))); twalk = twalk->next);

			if (twalk) {
				curtask=twalk;
			} else {
				/* New task, just create it */
				curtask = (tasklist_t *)calloc(1, sizeof(tasklist_t));
				curtask->key = strdup(p);
				/* add it to the list */
				if (taskhead == NULL) taskhead = curtask;
				else tasktail->next = curtask;
				tasktail = curtask;

				/* Default variable initialization */
				curtask->delay = DELAY;
				curtask->faildelay = FAIL_DELAY;

			}
			/* mark task as configured */
			curtask->cfload = 0;
		}
		else if (curtask && (strncasecmp(p, "CMD ", 4) == 0)) {
			p += 3;
			p += strspn(p, " \t");
			/* Handle + - options as well */
			if (*p == '+') {
				/* append to command */
				if (curtask->cmd) {
					int l1 = strlen(curtask->cmd);
					int l2 = strlen(p);
					char *newcmd = xcalloc(1, l1+l2+1);

					memcpy(newcmd, curtask->cmd, l1);
					memcpy(newcmd+l1, p, l2);
					newcmd[l1]=' '; /* this also overwrites the + */

					/* free and assign new */
					xfreeassign(curtask->cmd,newcmd);
				}
			} 
			else if (*p == '-') {
				/* remove from command */
				if (curtask->cmd) {
					int l = strlen(p)-1;
					if (l > 0) {
						char *found;

						while((found = strstr(curtask->cmd,p+1)) != NULL) {
							/* doing a copy - can not use strcpy as we are overlapping */
							char *s = found + l;

							while (*s) {
								*found=*s; 
								found++;
								s++;
							}

							*found=0;
						}
					} 
					else {
						errprintf("Configuration error, empty command removal (CMD -) for task %s\n", curtask->key);
					}
				}
			} else {
				xfreedup(curtask->cmd,p);
			}
		}
		else if (strncasecmp(p, "GROUP ", 6) == 0) {
			/* Note: GROUP can be used by itself to define a group, or inside a task definition */
			char *groupname;
			int maxuse;
			grouplist_t *gwalk;

			p += 6;
			p += strspn(p, " \t");
			groupname = p;
			p += strcspn(p, " \t");
			if (isdigit((int) *p)) maxuse = atoi(p); else maxuse = 1;

			/* Find or create the grouplist entry */
			for (gwalk = grouphead; (gwalk && (strcmp(gwalk->groupname, groupname))); gwalk = gwalk->next);
			if (gwalk == NULL) {
				gwalk = (grouplist_t *)malloc(sizeof(grouplist_t));
				gwalk->groupname = strdup(groupname);
				gwalk->maxuse = maxuse;
				gwalk->currentuse = 0;
				gwalk->next = grouphead;
				grouphead = gwalk;
			}

			if (curtask) curtask->group = gwalk;
		}
		else if (curtask && (strncasecmp(p, "INTERVAL ", 9) == 0)) {
			char *tspec;
			p += 9;
			curtask->interval = atoi(p);
			tspec = p + strspn(p, "0123456789");
			switch (*tspec) {
			  case 'm': curtask->interval *= 60; break;	/* Minutes */
			  case 'h': curtask->interval *= 3600; break;	/* Hours */
			  case 'd': curtask->interval *= 86400; break;	/* Days */
			}
		}
		else if (curtask && (strncasecmp(p, "CRONDATE ", 9) == 0)) {
			p+= 9;
			xfreedup(curtask->cronstr,p);
			if (curtask->crondate) crondatefree(curtask->crondate);
			curtask->crondate = parse_cron_time(curtask->cronstr);
			if (!curtask->crondate) {
				errprintf("Can't parse cron date: %s->%s\n", curtask->key, curtask->cronstr);
				curtask->disabled = 1;
			}
			curtask->interval = -1; /* disable interval */
		}
		else if (curtask && (strncasecmp(p, "MAXTIME ", 8) == 0)) {
			char *tspec;
			p += 8;
			curtask->maxruntime = atoi(p);
			tspec = p + strspn(p, "0123456789");
			switch (*tspec) {
			  case 'm': curtask->maxruntime *= 60; break;	/* Minutes */
			  case 'h': curtask->maxruntime *= 3600; break;	/* Hours */
			  case 'd': curtask->maxruntime *= 86400; break;	/* Days */
			}
		}
		else if (curtask && (strncasecmp(p, "FAILDELAY ", 10) == 0)) {
			char *tspec;
			p += 10;
			curtask->faildelay = atoi(p);
			tspec = p + strspn(p, "0123456789");
			switch (*tspec) {
			  case 'm': curtask->faildelay *= 60; break;	/* Minutes */
			  case 'h': curtask->faildelay *= 3600; break;	/* Hours */
			  case 'd': curtask->faildelay *= 86400; break;	/* Days */
			}
		}
		else if (curtask && (strncasecmp(p, "LOGFILE ", 8) == 0)) {
			p += 7;
			p += strspn(p, " \t");
			xfreedup(curtask->logfile,p);
		}
		else if (curtask && (strncasecmp(p, "PIDFILE ", 8) == 0)) {
			p += 7;
			p += strspn(p, " \t");
			xfreedup(curtask->pidfile,p);
		}
		else if (curtask && (strcasecmp(p, "SENDHUP") == 0)) {
			curtask->sendhup = 1;
		}
		else if (curtask && (strncasecmp(p, "NEEDS ", 6) == 0)) {
			p += 6;
			p += strspn(p, " \t");
			for (twalk = taskhead; (twalk && strcmp(twalk->key, p)); twalk = twalk->next);
			if (twalk) {
				curtask->depends = twalk;
			}
			else {
				errprintf("Configuration error, unknown dependency %s->%s\n", curtask->key, p);
			}
		}
		else if (curtask && (strncasecmp(p, "DELAY ", 6) == 0)) {
			char *tspec;
			p += 6;
			curtask->delay = atoi(p);
			tspec = p + strspn(p, "0123456789");
			switch (*tspec) {
			  case 'm': curtask->delay *= 60; break;	/* Minutes */
			  case 'h': curtask->delay *= 3600; break;	/* Hours */
			  case 'd': curtask->delay *= 86400; break;	/* Days */
			}
		}
		else if (curtask && (strncasecmp(p, "ENVFILE ", 8) == 0)) {
			p += 7;
			p += strspn(p, " \t");
			xfreedup(curtask->envfile,p);
		}
		else if (curtask && (strncasecmp(p, "ENVAREA ", 8) == 0)) {
			p += 7;
			p += strspn(p, " \t");
			xfreedup(curtask->envarea,p);
		}
		else if (curtask && (strcasecmp(p, "DISABLED") == 0)) {
			curtask->disabled = 1;
		}
		else if (curtask && (strcasecmp(p, "ENABLED") == 0)) {
			curtask->disabled = 0;
		}
		else if (curtask && (strncasecmp(p, "ONHOST ", 7) == 0)) {
			regex_t cpattern;
			int status;

			p += 7;
			p += strspn(p, " \t");

			xfreedup(curtask->onhostptn,p);

			/* Match the hostname against the pattern; if it doesn't match then disable the task */
			status = regcomp(&cpattern, curtask->onhostptn, REG_EXTENDED|REG_ICASE|REG_NOSUB);
			if (status == 0) {
				status = regexec(&cpattern, myhostname, 0, NULL, 0);
				if (status == REG_NOMATCH) curtask->disabled = 1;
			}
			else {
				errprintf("ONHOST pattern '%s' is invalid\n", p);
			}
		}
	}
	stackfclose(fd);
	freestrbuffer(inbuf);

	/*
	 * A task back without a command marks a read that did not see the whole
	 * file: no valid config drops a CMD (DISABLED is how a task is switched
	 * off), but one caught mid-rewrite has that shape. Such a task cannot run
	 * - the forked child hands the NULL to expand_env() and dies before exec.
	 */
	for (twalk = taskhead; (twalk); twalk = twalk->next) {
		if ((twalk->cfload != -1) && (twalk->cmd == NULL)) {
			errprintf("Configuration error, no command for task %s\n", twalk->key);
			incomplete = 1;
		}
	}

	/*
	 * Do not apply a short read: every section it did not reach looks deleted,
	 * so the tasks below the cut - xymond among them - would be killed off
	 * silently. The file list is dropped so the next pass re-reads
	 * unconditionally rather than trusting a timestamp taken mid-write.
	 *
	 * The first load has nothing to protect and nothing running, so refusing
	 * outright would start nothing at all: there, drop just the tasks with no
	 * command.
	 */
	if (incomplete && !firstload) {
		errprintf("Incomplete tasklist configuration - keeping the previous one\n");

		/*
		 * Unlink first, restore second: the copy is what tells a pre-existing
		 * task from one this read created, and restore_task() releases it.
		 * The other way round every task looked new, and the whole list was
		 * freed while its children ran on unsupervised. Groups go the same
		 * way, down to the mark; entries below it were there before the read.
		 * Nothing unlinked here was ever started, so there is no pid to see to.
		 */
		while (grouphead && (grouphead != groupmark)) {
			grouplist_t *gtmp = grouphead;
			grouphead = grouphead->next;
			if (gtmp->groupname) xfree(gtmp->groupname);
			xfree(gtmp);
		}

		while (taskhead && (taskhead->copy == NULL)) {
			tasklist_t *tmp = taskhead;
			taskhead = taskhead->next;
			free_task_config(tmp); xfreenull(tmp->key); xfree(tmp);
		}
		twalk = taskhead;
		while (twalk && twalk->next) {
			if (twalk->next->copy == NULL) {
				tasklist_t *tmp = twalk->next;
				twalk->next = tmp->next;
				free_task_config(tmp); xfreenull(tmp->key); xfree(tmp);
			}
			else twalk = twalk->next;
		}
		for (tasktail = taskhead; (tasktail && tasktail->next); tasktail = tasktail->next);

		for (twalk = taskhead; (twalk); twalk = twalk->next) {
			if (twalk->copy) restore_task(twalk);
		}

		stackfclist(&configfiles);
		configfiles = NULL;
		return;
	}

	/* Running tasks that have been deleted or changed are killed off now. */
	for (twalk = taskhead; (twalk); twalk = twalk->next) {
		char *oldpidfile, *pidfn = NULL;

		if ((twalk->cfload != -1) && (twalk->cmd == NULL)) twalk->cfload = -1;

		/* The path the child wrote to: the re-read cleared twalk->pidfile,
		   and the comparison below frees the copy's. So it is read here.
		   pidfn is expand_env()'s static buffer: no other expand_env() call
		   may come between this one and the unlink()s of pidfn below. */
		oldpidfile = (twalk->copy ? twalk->copy->pidfile : twalk->pidfile);
		if (oldpidfile) pidfn = expand_env(oldpidfile);

		/* compare the current settings with the copy - if we have one */
		if (twalk->cfload == 0) {
			if (twalk->copy) {
				/* compare the current version with the new version and decide if we have changed */
				int changed=0;
				int reload=0;
				/* first the numeric ones */
				if (twalk->disabled!=twalk->copy->disabled) { changed++; }
				if (twalk->interval!=twalk->copy->interval) { changed++; }
				if (twalk->maxruntime!=twalk->copy->maxruntime) { changed++; }
				if (twalk->faildelay!=twalk->copy->faildelay) { changed++; }
				if (twalk->delay!=twalk->copy->delay) { changed++; }
				if (twalk->sendhup!=twalk->copy->sendhup) { changed++; }
				if (twalk->group!=twalk->copy->group) { changed++; reload++;}
				/* then the string versions */
#define twalkstrcmp(k,doreload) {					\
					if (twalk->k!=twalk->copy->k) {	\
						if (twalk->copy->k) {	\
							if (twalk->k) {	\
								if (strcmp(twalk->k,twalk->copy->k)) { \
									changed++;reload+=doreload; \
								}	\
							} else {	\
								changed++;reload+=doreload; \
							}		\
							/* we can always delete the copy*/ \
							xfree(twalk->copy->k); \
							twalk->copy->k=NULL; \
						} else {		\
							changed++;reload+=doreload; \
						}			\
					}				\
				}
				twalkstrcmp(cmd,1);
				twalkstrcmp(logfile,1);
				twalkstrcmp(pidfile,1);
				twalkstrcmp(envfile,1);
				twalkstrcmp(envarea,1);
				twalkstrcmp(onhostptn,0);
				twalkstrcmp(cronstr,0);
				if ((twalk->copy->cronstr == NULL) && twalk->copy->crondate) {
					crondatefree(twalk->copy->crondate);
					twalk->copy->crondate = NULL;
				}
				
				/* we can release the copy now - not using xfree, as this releases it from the list making a mess...*/
				xfreenull(twalk->copy);
				/* now make the decision for reloading 
				   - if we have changed, then we may assign cfload,
				   - otherwise the entry does not exist any longer */
				if (reload) { reload=1;}
				if (changed) { twalk->cfload=reload; }
			} else {
				/* new object, so we need to do this */
				twalk->cfload=1;
			}
		}

		/* and based on this decide what to do */
		switch (twalk->cfload) {
		  case -1:
			/* Kill the task, if active */
			if (twalk->pid) {
				dbgprintf("Killing task %s PID %d\n", twalk->key, (int)twalk->pid);
				twalk->beingkilled = 1;
				/* A periodic task runs in its own group: signal the group, so
				 * what it detached (the client's vmstat) stops too, and record
				 * the group in case a member outlives the signal -- the struct
				 * is freed below, so stop could not otherwise reach it. */
				if (twalk->owngroup) {
					kill(-twalk->pid, SIGTERM);
					if (group_has_members(twalk->pid)) leftover_add(twalk->pid);
				}
				else kill(twalk->pid, SIGTERM);
			}
			/* Always remove pidfn, even if it wasn't running */
			if (pidfn) unlink(pidfn);

			/* And prepare to free this tasklist entry */
			xfreenull(twalk->key); 
			xfreenull(twalk->cmd); 
			xfreenull(twalk->logfile);
			xfreenull(twalk->pidfile);
			xfreenull(twalk->envfile);
			xfreenull(twalk->envarea);
			xfreenull(twalk->onhostptn);
			xfreenull(twalk->cronstr);
			if (twalk->crondate) crondatefree(twalk->crondate);
			break;

		  case 0:
			/* Do nothing */
			break;

		  case 1:
			/* Bounce the task, if it is active */
			if (twalk->pid) {
				dbgprintf("Killing task %s PID %d\n", twalk->key, (int)twalk->pid);
				twalk->beingkilled = 1;
				/* A periodic task runs in its own group: signal the group so its
				 * detached collector stops too. The struct stays, so the reaper
				 * tracks the group if a member outlives the signal. */
				kill(twalk->owngroup ? -twalk->pid : twalk->pid, SIGTERM);
			}
			/* Always remove pidfn, even if it wasn't running */
			if (pidfn) unlink(pidfn);

			break;
		}
	}

	/* First clean out dead tasks at the start of the list */
	while (taskhead && (taskhead->cfload == -1)) {
		tasklist_t *tmp;

		tmp = taskhead;
		taskhead = taskhead->next;
		xfree(tmp);
	}

	/* Then unlink and free those inside the list */
	twalk = taskhead;
	while (twalk && twalk->next) {
		tasklist_t *tmp;

		if (twalk->next->cfload == -1) {
			tmp = twalk->next;
			twalk->next = tmp->next;
			xfree(tmp);
		}
		else twalk = twalk->next;
	}

	if (taskhead == NULL) 
		tasktail = NULL;
	else {
		tasktail = taskhead;
		while (tasktail->next) tasktail = tasktail->next;
	}

	/* Make sure group usage counts are correct (groups can change) */
	for (twalk = taskhead; (twalk); twalk = twalk->next) {
		if (twalk->group) twalk->group->currentuse = 0;
	}
	for (twalk = taskhead; (twalk); twalk = twalk->next) {
		if (twalk->group && twalk->pid) twalk->group->currentuse++;
	}
}

void sig_handler(int signum)
{
	switch (signum) {
	  case SIGCHLD:
		break;

	  case SIGHUP:
		nextcfgload = 0;
		dologswitch = 1;
		break;

	  case SIGINT:
	  case SIGTERM:
		running = 0;
		break;
	}
}

int main(int argc, char *argv[])
{
	tasklist_t *twalk, *dwalk;
	grouplist_t *gwalk;
	int argi;
	int daemonize = 1;
	int verbose = 0;
	int dumpconfig = 0;
	struct stat st;
	char *config = NULL;
	char *logfn = NULL;
	char *pidfn = NULL;
	pid_t cpid;
	int status;
	int switching = 0;	/* This pass's copy of the log-switch flag */
	struct sigaction sa;
	char *envarea = NULL;

	for (argi=1; (argi < argc); argi++) {
		if (strcmp(argv[argi], "--debug") == 0) {
			debug = 1;
		}
		else if (strcmp(argv[argi], "--no-daemon") == 0) {
			daemonize = 0;
		}
		else if (strcmp(argv[argi], "--verbose") == 0) {
			verbose = 1;
		}
		else if (argnmatch(argv[argi], "--config=")) {
			char *p = strchr(argv[argi], '=');
			config = strdup(expand_env(p+1));
		}
		else if (argnmatch(argv[argi], "--log=")) {
			char *p = strchr(argv[argi], '=');
			logfn = strdup(expand_env(p+1));
		}
		else if (argnmatch(argv[argi], "--area=")) {
			char *p = strchr(argv[argi], '=');
			envarea = strdup(p+1);
		}
		else if (argnmatch(argv[argi], "--env=")) {
			char *p = strchr(argv[argi], '=');
			loadenv(p+1, envarea);
		}
		else if (argnmatch(argv[argi], "--pidfile=")) {
			char *p = strchr(argv[argi], '=');
			pidfn = strdup(expand_env(p+1));
		}
		else if (strcmp(argv[argi], "--dump") == 0) {
			dumpconfig = 1;
		}
		else {
			fprintf(stderr,"%s: Unsupported argument: %s\n",argv[0],argv[argi]);
			fflush(stderr);
			return 1;
		}
	}

	/* Find config */
	if (!config) {
		if (stat("/etc/tasks.cfg", &st) != -1) config = strdup("/etc/tasks.cfg");
		else if (stat("/etc/xymon/tasks.cfg", &st) != -1) config = strdup("/etc/xymon/tasks.cfg");
		else if (stat("/etc/xymon-client/clientlaunch.cfg", &st) != -1) config = strdup("/etc/xymon-client/clientlaunch.cfg");
		else if (xgetenv("XYMONHOME")) {
			config = (char *)malloc(strlen(xgetenv("XYMONHOME")) + strlen("/etc/tasks.cfg") + 1);
			sprintf(config, "%s/etc/tasks.cfg", xgetenv("XYMONHOME"));
		}
		if (config) dbgprintf("Using config file: %s\n", config);
	}
	if (!config || stat(config, &st) == -1) {
		fprintf(stderr,"%s: Error reading config file %s\n", argv[0], config);
		fflush(stderr);
		return 1;
	}

	/* Dump configuration */
	if (dumpconfig) {
		forcereload=1;
		load_config(config);
		forcereload=0;
		for (gwalk = grouphead; (gwalk); gwalk = gwalk->next) {
			if (gwalk->maxuse > 1) printf("GROUP %s %d\n", gwalk->groupname, gwalk->maxuse);
		}
		printf("\n");
		for (twalk = taskhead; (twalk); twalk = twalk->next) {
			printf("[%s]\n", twalk->key);
			printf("\tCMD %s\n", twalk->cmd);
			if (twalk->disabled)     printf("\tDISABLED\n");
			if (twalk->group)        printf("\tGROUP %s\n", twalk->group->groupname);
			if (twalk->depends)      printf("\tNEEDS %s\n", twalk->depends->key);
			if (twalk->delay != DELAY) printf("\tDELAY %d\n", twalk->delay);
			if (twalk->interval > 0) printf("\tINTERVAL %d\n", twalk->interval);
			if (twalk->cronstr)      printf("\tCRONDATE %s\n", twalk->cronstr);
			if (twalk->maxruntime)   printf("\tMAXTIME %d\n", twalk->maxruntime);
			if (twalk->faildelay != FAIL_DELAY) printf("\tFAILDELAY %d\n", twalk->faildelay);
			if (twalk->logfile)      printf("\tLOGFILE %s\n", twalk->logfile);
			if (twalk->pidfile)      printf("\tPIDFILE %s\n", twalk->pidfile);
			if (twalk->sendhup)      printf("\tSENDHUP\n");
			if (twalk->envfile)      printf("\tENVFILE %s\n", twalk->envfile);
			if (twalk->envarea)      printf("\tENVAREA %s\n", twalk->envarea);
			if (twalk->onhostptn)    printf("\tONHOST %s\n", twalk->onhostptn);
			printf("\n");
		}
		fflush(stdout);
		return 0;
	}

	/* Go daemon */
	if (daemonize) {
		pid_t childpid;

		/* Become a daemon */
		childpid = fork();
		if (childpid < 0) {
			/* Fork failed */
			errprintf("Could not fork child\n");
			exit(1);
		}
		else if (childpid > 0) {
			/* Parent exits */
			if (pidfn) {
				FILE *pidfd = fopen(pidfn, "w");

				if (pidfd) {
					fprintf(pidfd, "%d\n", (int)childpid);
					fclose(pidfd);
				}
			}

			exit(0);
		}
		/* Child (daemon) continues here */
		setsid();
	}

	/* If using a logfile, switch stdout and stderr to go there */
	if (logfn) {
		/* Should we close stdin here ? No ... */
		reopen_file("/dev/null", "r", stdin);
		reopen_file(logfn, "a", stdout);
		reopen_file(logfn, "a", stderr);
	}

	save_errbuf = 0;
	setup_signalhandler("xymonlaunch");
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = sig_handler;
	sigaction(SIGHUP, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	/* An interrupt from the terminal reaches the foreground process group
	   only, which no longer holds the periodic tasks: stop as for SIGTERM,
	   so that they are ended too. */
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGCHLD, &sa, NULL);

	errprintf("xymonlaunch starting\n");
	while (running) {
		time_t now = gettimer();
		struct timeval curtime;
		struct tm tt;
		int thisminute = -1;

		gettimeofday(&curtime, NULL);
		gmtime_r(&curtime.tv_sec, &tt);
		thisminute = tt.tm_min;

		if (now >= nextcfgload) {
			load_config(config);
			nextcfgload = (now + 30);
		}

		/* Captured once per pass, and cleared here: a HUP arriving after the
		   checks below belongs to the next pass, where clearing it at the
		   bottom dropped it as though it had been acted on. */
		switching = dologswitch;
		if (switching) dologswitch = 0;

		if (logfn && switching) {
			reopen_file(logfn, "a", stdout);
			reopen_file(logfn, "a", stderr);
		}

		leftovers_drop_empty();

		/* Pick up children that have terminated */
		while ((cpid = wait3(&status, WNOHANG, NULL)) > 0) {
			for (twalk = taskhead; (twalk && (twalk->pid != cpid)); twalk = twalk->next);
			if (twalk) {
				if (twalk->owngroup && group_has_members(cpid)) {
					dbgprintf("Task %s left processes running in group %d\n", twalk->key, (int)cpid);
					leftover_add(cpid);
				}
				twalk->owngroup = 0;
				twalk->pid = 0;
				twalk->beingkilled = 0;
				/* The pid in there is gone, and the system may hand that
				   number to someone else. A task that runs on an interval
				   writes a new one when it next starts. */
				if (twalk->pidfile) unlink(expand_env(twalk->pidfile));
				if (WIFEXITED(status)) {
					twalk->exitcode = WEXITSTATUS(status);
					if (twalk->exitcode) {
						errprintf("Task %s terminated, status %d\n", twalk->key, twalk->exitcode);
						twalk->failcount++;
					}
					else {
						twalk->failcount = 0;
					}
				}
				else if (WIFSIGNALED(status)) {
					twalk->exitcode = -WTERMSIG(status);
					twalk->failcount++;
					errprintf("Task %s terminated by signal %d\n", twalk->key, abs(twalk->exitcode));
				}

				if (twalk->group) twalk->group->currentuse--;

				/* Tasks that depend on this task should be killed ... */
				for (dwalk = taskhead; (dwalk); dwalk = dwalk->next) {
					if ((dwalk->depends == twalk) && (dwalk->pid > 0)) {
						dwalk->beingkilled = 1;
						/* A periodic dependent with all it started, as on stop. */
						kill((dwalk->owngroup ? -dwalk->pid : dwalk->pid), SIGTERM);
					}
				}
			}
		}

		/* See what new tasks need to get going */
		dbgprintf("\n");
		dbgprintf("Starting tasklist scan\n");
		crongettime();
		for (twalk = taskhead; (twalk); twalk = twalk->next) {
			if ( (twalk->pid == 0) && !twalk->disabled && 
			       ( ((twalk->interval >= 0) && (now >= (twalk->laststart + twalk->interval))) || /* xymon interval condition */
			         (twalk->crondate && (twalk->cronmin != thisminute) && cronmatch(twalk->crondate) ) /* cron date, has not had run attempt this minute */
			       ) 
			   ) {
				if (twalk->depends) {
					if (twalk->depends->pid == 0) {
						dbgprintf("Postponing start of %s due to %s not yet running\n",
							twalk->key, twalk->depends->key);
						continue;
					}
					else if (twalk->depends->laststart > (now - twalk->delay)) {
						dbgprintf("Postponing start of %s until %s running for %d seconds\n",
							twalk->key, twalk->depends->key, twalk->delay);
						continue;
					}
				}

				if (twalk->group && (twalk->group->currentuse >= twalk->group->maxuse)) {
					dbgprintf("Postponing start of %s due to group %s being busy\n",
						twalk->key, twalk->group->groupname);
					continue;
				}

				if ((twalk->failcount > 0) && twalk->faildelay && ((twalk->laststart + twalk->faildelay) < now)) {
					if (twalk->onhold) errprintf("Releasing [%s] from failure hold\n", twalk->key);
					twalk->onhold = 0;
					twalk->failcount = 0;
				}

				/* The hold and its release are each said once, and only for
				   a task that was held: the release above also runs for a
				   task whose failures are further apart than FAILDELAY, and
				   reported releasing it from a hold it never had. */
				if (twalk->faildelay && (twalk->failcount > MAX_FAILS)) {
					if (!twalk->onhold) {
						errprintf("Postponing restart of [%s] for %d seconds from last start due to multiple failures\n", twalk->key, twalk->faildelay);
						twalk->onhold = 1;
					}
					dbgprintf("Postponing start of [%s] for %d seconds due to multiple failures\n", twalk->key, twalk->faildelay);
					continue;
				}

				if (twalk->laststart > (now - 5)) {
					dbgprintf("Postponing start of %s, will not try more than once in 5 seconds\n", twalk->key);
					continue;
				}

				dbgprintf("About to start task %s\n", twalk->key);

				twalk->laststart = now;
				if (twalk->crondate) twalk->cronmin = thisminute;
				twalk->owngroup = periodic(twalk);
				twalk->pid = fork();
				if (twalk->pid == 0) {
					/* Exec the task */
					char *cmd;
					char **cmdargs = NULL;
					static char tasksleepenv[20],bbsleepenv[20];

					/* Here and in the parent: whichever runs first, the
					   group exists before either of them relies on it. */
					if (twalk->owngroup) setpgid(0, 0);

					/* Setup environment */
					if (twalk->envfile) {
						dbgprintf("%s -> Loading environment from %s area %s\n", 
							twalk->key, expand_env(twalk->envfile), 
							(twalk->envarea ? twalk->envarea : ""));
						loadenv(expand_env(twalk->envfile), twalk->envarea);
					}

					/* Setup TASKSLEEP to match the interval */
					sprintf(tasksleepenv, "TASKSLEEP=%d", twalk->interval);
					sprintf(bbsleepenv, "BBSLEEP=%d", twalk->interval);	/* For compatibility */
					putenv(tasksleepenv); putenv(bbsleepenv);

					/* Setup command line and arguments */
					cmdargs = setup_commandargs(twalk->cmd, &cmd);

					/* Point stdout/stderr to a logfile, if requested */
					if (twalk->logfile) {
						char *logfn = expand_env(twalk->logfile);
						char *logfnenv = (char *)malloc(strlen(logfn) + 30);
						sprintf(logfnenv, "XYMONLAUNCH_LOGFILENAME=%s", logfn);
						putenv(logfnenv);	/* So daemon knows what to reopen on -HUP */

						dbgprintf("%s -> Assigning stdout/stderr to log '%s'\n", twalk->key, logfn);

						reopen_file(logfn, "a", stdout);
						reopen_file(logfn, "a", stderr);
					}

					/* Print our pid to a pidfile, if requested */
					if (twalk->pidfile) {
						char *pidfn = expand_env(twalk->pidfile);
						FILE *pidfd = fopen(pidfn, "w");

						dbgprintf("%s -> Writing PID to '%s'\n", twalk->key, pidfn);

						if (pidfd) {
							fprintf(pidfd, "%lu\n", (unsigned long)getpid());
							fclose(pidfd);
						}
						else {
							errprintf("Could not write PID to %s for command '%s': %s\n",
								pidfn, twalk->key, strerror(errno));
						}
					}

					/* Go! */
					dbgprintf("%s -> Running '%s', XYMONHOME=%s\n", twalk->key, cmd, xgetenv("XYMONHOME"));
					execvp(cmd, cmdargs);

					/* Should never go here */
					errprintf("Could not start task %s using command '%s': %s\n", 
						   twalk->key, cmd, strerror(errno));
					exit(0);
				}
				else if (twalk->pid == -1) {
					/* Fork failed */
					errprintf("Fork failed!\n");
					twalk->pid = 0;
					twalk->owngroup = 0;
				}
				else {
					/* If the group was never created -- a real setpgid failure,
					 * not EACCES (the child already ran its own setpgid and
					 * exec'd) -- clear owngroup, so stop signals the task alone
					 * rather than a group number that does not exist. */
					if (twalk->owngroup && (setpgid(twalk->pid, twalk->pid) != 0) && (errno != EACCES))
						twalk->owngroup = 0;
					if (twalk->group) twalk->group->currentuse++;
					if (verbose) errprintf("Task %s started with PID %d\n", twalk->key, (int)twalk->pid);
				}
			}
			else if (twalk->pid > 0) {
				dbgprintf("Task %s active with PID %d\n", twalk->key, (int)twalk->pid);
				if (twalk->maxruntime && ((now - twalk->laststart) > twalk->maxruntime)) {
					errprintf("Killing hung task %s (PID %d) after %d seconds\n",
						  twalk->key, (int)twalk->pid,
						  (now - twalk->laststart));
					/* A hung periodic task with all it started: what it
					   started is what hangs as often as not. */
					kill((twalk->owngroup ? -twalk->pid : twalk->pid), (twalk->beingkilled ? SIGKILL : SIGTERM));
					twalk->beingkilled = 1; /* Next time it's a real kill */
				}
				else if (switching && twalk->sendhup) {
					dbgprintf("Sending HUP to %s with PID %d for log switch\n", twalk->key, (int)twalk->pid);
					kill(twalk->pid, SIGHUP);
				}
			}
			/* Crondate + our flag isn't set and we don't need to run... reset the minute value to the flag. */
			/* This clears whenever the minute has changed */
			if (twalk->crondate && (twalk->cronmin != -1) && !cronmatch(twalk->crondate)) twalk->cronmin = -1;
		}

		sleep(5);
	}

	/* Shutdown running tasks. A periodic one with everything it started; one
	   that stays up alone, so that its children end when it tells them to. */
	for (twalk = taskhead; (twalk); twalk = twalk->next) {
		if (twalk->pid) kill((twalk->owngroup ? -twalk->pid : twalk->pid), SIGTERM);
		/* Nothing reaps them from here, so the unlink done at reap time
		   never runs: their pidfiles would outlive the whole launcher. */
		if (twalk->pidfile) unlink(expand_env(twalk->pidfile));
	}

	/* And what periodic tasks that have exited left running */
	leftovers_drop_empty();
	while (leftovers) {
		leftover_t *l = leftovers;

		/* A bare PGID is not confirmed to still be this task's. Once its
		 * group is empty the number is free, and the system may hand it to an
		 * unrelated process that leads a group of its own; if that happens
		 * before leftovers_drop_empty() sees the group empty -- it looks every
		 * pass of the main loop, and once more just above -- that group is
		 * signalled here. Closing it fully needs a per-task anchor process
		 * whose live pid pins the group id for the launcher's lifetime. */
		dbgprintf("Ending what a task left running in group %d\n", (int)l->pgid);
		kill(-l->pgid, SIGTERM);
		leftovers = l->next;
		xfree(l);
	}

	/*
	 * Our own pidfile goes now, not after the wait below. What starts
	 * the next xymonlaunch may not wait for this one to exit -- a start
	 * run by hand meanwhile, or an installed script older than the ones
	 * shipped with this version -- so the next one may have written this
	 * same file by the time the wait ends, and removing it then would
	 * remove the pidfile of that one. Even now
	 * it may already be that one's, so it goes only while it still
	 * names us: the daemon's parent wrote our pid there.
	 */
	if (pidfn) {
		FILE *pidfd = fopen(pidfn, "r");
		long filepid = 0;

		if (pidfd) {
			if (fscanf(pidfd, "%ld", &filepid) != 1) filepid = 0;
			fclose(pidfd);
		}
		if (filepid == (long)getpid()) unlink(pidfn);
	}

	/*
	 * Wait for them before exiting. What stops us and waits for our exit
	 * takes it for the end of the stop: systemd's KillMode=process unit
	 * starts the next xymonlaunch as soon as we are gone. A task still
	 * finishing -- xymond writing its checkpoint -- would otherwise run
	 * beside the one started next (#1081). Bounded, so a task that
	 * ignores SIGTERM cannot hold the stop forever; it is left running,
	 * as before. Only our own children are waited for: what a task
	 * started itself, as xymond_channel does its worker, is not.
	 */
	{
		time_t giveup = gettimer() + STOPWAIT;
		pid_t cpid;

		while ((cpid = waitpid(-1, NULL, WNOHANG)) != -1) {
			if (cpid > 0) continue;
			if (gettimer() >= giveup) {
				errprintf("Tasks still running %d seconds after SIGTERM, exiting without them\n", STOPWAIT);
				break;
			}
			usleep(100000);
		}
	}

	return 0;
}

