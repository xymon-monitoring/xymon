/*----------------------------------------------------------------------------*/
/* Xymon monitor library.                                                     */
/*                                                                            */
/* This is a library module, part of libxymon.                                */
/* It contains routines for URL parsing and mangling.                         */
/*                                                                            */
/* Copyright (C) 2002-2011 Henrik Storner <henrik@storner.dk>                 */
/*                                                                            */
/* This program is released under the GNU General Public License (GPL),       */
/* version 2. See the file "COPYING" for details.                             */
/*                                                                            */
/*----------------------------------------------------------------------------*/

static char rcsid[] = "$Id$";

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <sys/param.h>
#include <netdb.h>

#include "libxymon.h"

int obeybbproxysyntax = 0;	/* Big Brother can put proxy-spec in a URL, with "http://proxy/bla;http://target/foo" */

/* This is used for loading a .netrc file with hostnames and authentication tokens. */
typedef struct loginlist_t {
	char *host;
	char *auth;
	struct loginlist_t *next;
} loginlist_t;

static loginlist_t *loginhead = NULL;


/*
 * Convert a URL with "%XX" hexadecimal escaped style bytes into normal form.
 * Result length will always be <= source length.
 */
char *urlunescape(char *url)
{
	static char *result = NULL;
	char *pin, *pout;

	pin = url;
	if (result) xfree(result);
	pout = result = (char *) malloc(strlen(url) + 1);
	while (*pin) {
		if (*pin == '+') {
			*pout = ' ';
			pin++;
		}
		else if (*pin == '%') {
			pin++;
			if ((strlen(pin) >= 2) && isxdigit((int)*pin) && isxdigit((int)*(pin+1))) {
				*pout = 16*hexvalue(*pin) + hexvalue(*(pin+1));
				pin += 2;
			}
			else {
				*pout = '%';
				pin++;
			}
		}
		else {
			*pout = *pin;
			pin++;
		}

		pout++;
	}

	*pout = '\0';

	return result;
}

/*
 * Get an environment variable (eg: QUERY_STRING) and do CGI decoding of it.
 */
char *urldecode(char *envvar)
{
	if (xgetenv(envvar) == NULL) return NULL;

	return urlunescape(xgetenv(envvar));
}

/*
 * Do a CGI encoding of a URL, i.e. unusual chars are converted to %XX.
 */
char *urlencode(char *s)
{
	STATIC_SBUF_DEFINE(result);
	char *inp, *outp;

	if (result == NULL) {
		SBUF_MALLOC(result, 1024);
	}
	outp = result;

	for (inp = s; (*inp); inp++) {
		if ((outp - result) > (result_buflen - 5)) {
			int offset = (outp - result);

			SBUF_REALLOC(result, result_buflen + 1024);
			outp = result + offset;
		}

		if ( ( (*inp >= 'a') && (*inp <= 'z') ) ||
		     ( (*inp >= 'A') && (*inp <= 'Z') ) ||
		     ( (*inp >= '0') && (*inp <= '9') ) ) {
			*outp = *inp;
			outp++;
		}
		else {
			/* Two hex digits, and of the byte: a plain char is signed on many
			   platforms, so 0xe9 gave "%ffffffe9", of which the step below kept
			   "%ff", and 0x09 gave "%9" with the NUL then stepped over. The
			   second cast is the unsigned int that "%x" takes. */
			snprintf(outp, (result_buflen - (outp - result)), "%%%02x", (unsigned int)(unsigned char)*inp);
			outp += 3;
		}
	}

	*outp = '\0';
	return result;
}

/*
 * Check if a URL contains only safe characters.
 * This is not really needed any more, since there are no more CGI
 * shell-scripts that directly process the QUERY_STRING parameter.
 */
int urlvalidate(char *query, char *validchars)
{
#if 0
	static int valid;
	char *p;

	if (validchars == NULL) validchars = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ,.-:&_%=*+/ ";

	for (p=query, valid=1; (valid && *p); p++) {
		valid = (strchr(validchars, *p) != NULL);
	}

	return valid;
#else
	return 1;
#endif
}

/*
 * Load the $HOME/.netrc file with authentication tokens for HTTP tests.
 */
static void load_netrc(void)
{

#define WANT_TOKEN   0
#define MACHINEVAL   1
#define LOGINVAL     2
#define PASSVAL      3
#define OTHERVAL     4

	static int loaded = 0;

	char netrcfn[MAXPATHLEN];
	FILE *fd;
	strbuffer_t *inbuf;
	char *host, *login, *password, *p;
	int state = WANT_TOKEN;

	if (loaded) return;
	loaded = 1;

	MEMDEFINE(netrcfn);

	/* Look for $XYMONHOME/etc/netrc first, then the default ~/.netrc */
	snprintf(netrcfn, sizeof(netrcfn), "%s/etc/netrc", xgetenv("XYMONHOME"));
	fd = fopen(netrcfn, "r");
	/* Can HOME be undefined ? Yes, on Solaris when started during boot */
	if ((fd == NULL) && getenv("HOME")) {
		snprintf(netrcfn, sizeof(netrcfn), "%s/.netrc", xgetenv("HOME"));
		fd = fopen(netrcfn, "r");
	}

	if (fd == NULL) {
		MEMUNDEFINE(netrcfn);
		return;
	}

	host = login = password = NULL;
	initfgets(fd);
	inbuf = newstrbuffer(0);
	while (unlimfgets(inbuf, fd)) {
		sanitize_input(inbuf, 0, 0);

		if (STRBUFLEN(inbuf) != 0) {
			p = strtok(STRBUF(inbuf), " \t");
			while (p) {
				switch (state) {
				  case WANT_TOKEN:
					if (strcmp(p, "machine") == 0) state = MACHINEVAL;
					else if (strcmp(p, "login") == 0) state = LOGINVAL;
					else if (strcmp(p, "password") == 0) state = PASSVAL;
					else if (strcmp(p, "account") == 0) state = OTHERVAL;
					else if (strcmp(p, "macdef") == 0) state = OTHERVAL;
					else if (strcmp(p, "default") == 0) {
						if (host) xfree(host); // discard old value
						host = strdup(""); // so it's safe to xfree()
						state = WANT_TOKEN;
					}
					else state = WANT_TOKEN;
					break;

				  case MACHINEVAL:
					if (host) xfree(host); // discard old value
					host = strdup(p); state = WANT_TOKEN; break;

				  case LOGINVAL:
					if (login) xfree(login); // discard old value
					login = strdup(p); state = WANT_TOKEN; break;

				  case PASSVAL:
					if (password) xfree(password); // discard old value
					password = strdup(p); state = WANT_TOKEN; break;

				  case OTHERVAL:
				  	state = WANT_TOKEN; break;
				}

				if (host && login && password) {
					loginlist_t *item = (loginlist_t *) malloc(sizeof(loginlist_t));
					unsigned int login_len = strlen(login) + strlen(password) + 1;

					item->host = strdup(host);
					item->auth = (char *) malloc(login_len + 1);
					snprintf(item->auth, login_len + 1, "%s:%s", login, password);
					item->next = loginhead;
					loginhead = item;

					xfree(host);
					xfree(login);
					xfree(password);
				}

				p = strtok(NULL, " \t");
			}
		}
	}
	// clean up any leftovers
	if (host) xfree(host);
	if (login) xfree(login);
	if (password) xfree(password);

	fclose(fd);
	freestrbuffer(inbuf);

	MEMUNDEFINE(netrcfn);
}

/*
 * Clean a URL of double-slashes.
 */
char *cleanurl(char *url)
{
	static char *cleaned = NULL;
	char *pin, *pout;
	int  lastwasslash = 0;

	if (cleaned == NULL)
		cleaned = (char *)malloc(strlen(url)+1);
	else {
		cleaned = (char *)realloc(cleaned, strlen(url)+1);
	}

	for (pin=url, pout=cleaned, lastwasslash=0; (*pin); pin++) {
		if (*pin == '/') {
			if (!lastwasslash) { 
				*pout = *pin; 
				pout++; 
			}
			lastwasslash = 1;
		}
		else {
			*pout = *pin; 
			pout++;
			lastwasslash = 0;
		}
	}
	*pout = '\0';

	return cleaned;
}


/*
 * Parse a URL into components, following the guidelines in RFC 1808.
 * This fills out a urlelem_t struct with the elements, and also
 * constructs a canonical form of the URL.
 */
void parse_url(char *inputurl, urlelem_t *url)
{

	char *tempurl;
	char *fragment = NULL;
	char *netloc;
	char *startp, *p;
	int haveportspec = 0;
	char *canonurl;
	int canonurllen;

	memset(url, 0, sizeof(urlelem_t));
	url->scheme = url->host = url->relurl = "";

	/* Get a temp. buffer we can molest */
	tempurl = strdup(inputurl);

	/* First cut off any fragment specifier */
	fragment = strchr(tempurl, '#'); if (fragment) *fragment = '\0';

	/* Get the scheme (protocol) */
	startp = tempurl;
	p = strchr(startp, ':');
	if (p) {
		*p = '\0';
		if (strncasecmp(startp, "https", 5) == 0) {
			url->scheme = "https";
			url->port = 443;
			if (strlen(startp) > 5) url->schemeopts = strdup(startp+5);
		} else if (strncasecmp(startp, "http", 4) == 0) {
			url->scheme = "http";
			url->port = 80;
			if (strlen(startp) > 4) url->schemeopts = strdup(startp+4);
		} else if (strncasecmp(startp, "ftps", 4) == 0) {
			url->scheme = "ftps";
			url->port = 990;
		} else if (strncasecmp(startp, "ftp", 3) == 0) {
			url->scheme = "ftp";
			url->port = 21;
		} else if (strncasecmp(startp, "ldaps", 5) == 0) {
			url->scheme = "ldaps";
			url->port = 389; /* ldaps:// URL's are non-standard, and must use port 389+STARTTLS */
		} else if (strncasecmp(startp, "ldap", 4) == 0) {
			url->scheme = "ldap";
			url->port = 389;
		}
		else {
			/* Unknown scheme! */
			errprintf("Unknown URL scheme '%s' in URL '%s'\n", startp, inputurl);
			url->scheme = strdup(startp);
			url->port = 0;
		}
		startp = (p+1);
	}
	else {
		errprintf("Malformed URL - no 'scheme:' in '%s'\n", inputurl);
		url->parseerror = 1;
		xfree(tempurl);
		return;
	}

	if (strncmp(startp, "//", 2) == 0) {
		startp += 2;
		netloc = startp;

		p = strchr(startp, '/');
		if (p) {
			*p = '\0';
			startp = (p+1);
		}
		else startp += strlen(startp);
	}
	else {
		errprintf("Malformed URL missing '//' in '%s'\n", inputurl);
		url->parseerror = 2;
		xfree(tempurl);
		return;
	}

	/* netloc is [username:password@]hostname[:port][=forcedIP] */
	p = strchr(netloc, '@');
	if (p) {
		*p = '\0';
		url->auth = strdup(urlunescape(netloc));
		netloc = (p+1);
	}
	p = strchr(netloc, '=');
	if (p) {
		url->ip = strdup(p+1);
		url->ipforced = 1;	/* a "=forcedIP", not a DNS answer */
		*p = '\0';
	}
	p = strchr(netloc, ':');
	if (p) {
		haveportspec = 1;
		*p = '\0';
		url->port = atoi(p+1);
	}

	url->host = strdup(netloc);
	if (url->port == 0) {
		struct servent *svc = getservbyname(url->scheme, NULL);
		if (svc) url->port = ntohs(svc->s_port);
		else {
			errprintf("Unknown scheme (no port) '%s'\n", url->scheme);
			url->parseerror = 3;
			xfree(tempurl);
			return;
		}
	}

	if (fragment) *fragment = '#';
	url->relurl = malloc(strlen(startp) + 2);
	snprintf(url->relurl, (strlen(startp)+2), "/%s", startp);

	if (url->auth == NULL) {
		/* See if we have it in the .netrc list */
		loginlist_t *walk;

		load_netrc();
		for (walk = loginhead; (walk && (strcmp(walk->host, url->host) != 0)); walk = walk->next) ;
		if (walk) url->auth = strdup(walk->auth);
	}

	/* Build the canonical form of this URL, free from all config artefacts */
	canonurllen = 1;
	canonurllen += strlen(url->scheme)+3;	/* Add room for the "://" */
	canonurllen += strlen(url->host);
	canonurllen += 6; 			/* Max. length of a port spec. */
	canonurllen += strlen(url->relurl);

	p = canonurl = (char *)malloc(canonurllen);
	p += snprintf(p, (canonurllen - (p - canonurl)), "%s://", url->scheme);
	/*
	 * Don't include authentication here, since it 
	 * may show up in clear text on the info page.
	 * And it is not used in URLs to access the site.
	 */
	p += snprintf(p, (canonurllen - (p - canonurl)), "%s", url->host);
	if (haveportspec) p += snprintf(p, (canonurllen - (p - canonurl)), ":%d", url->port);
	p += snprintf(p, (canonurllen - (p - canonurl)), "%s", url->relurl);
	url->origform = canonurl;

	xfree(tempurl);
	return;
}

/*
 * If a column name is column=NAME, pick out NAME.
 */
static char *gethttpcolumn(char *inp, char **name)
{
	char *nstart, *nend;

	nstart = inp;
	nend = strchr(nstart, ';');
	if (nend == NULL) {
		*name = NULL;
		return inp;
	}

	*nend = '\0';
	*name = strdup(nstart);
	*nend = ';';

	return nend+1;
}


/* 
 * Split a test-specification with a URL and optional 
 * post-data/expect-data/expect-type data into the URL itself 
 * and the other elements.
 * Un-escape data in the post- and expect-data.
 * Parse the URL.
 */
char *decode_url(char *testspec, weburl_t *weburl)
{
	static weburl_t weburlbuf;
	static urlelem_t desturlbuf, proxyurlbuf;

	char *inp, *p;
	char *urlstart, *poststart, *postcontenttype, *expstart, *proxystart, *okstart, *notokstart;
	urlstart = poststart = postcontenttype = expstart = proxystart = okstart = notokstart = NULL;

	/* If called with no buffer, use our own static one */
	if (weburl == NULL) {
		memset(&weburlbuf, 0, sizeof(weburl_t));
		memset(&desturlbuf, 0, sizeof(urlelem_t));
		memset(&proxyurlbuf, 0, sizeof(urlelem_t));

		weburl = &weburlbuf;
		weburl->desturl = &desturlbuf;
		weburl->proxyurl = NULL;
	}
	else {
		memset(weburl, 0, sizeof(weburl_t));
		weburl->desturl = (urlelem_t*) calloc(1, sizeof(urlelem_t));
		weburl->proxyurl = NULL;
	}

	inp = strdup(testspec);

	if (strncmp(inp, "content=", 8) == 0) {
		weburl->testtype = WEBTEST_CONTENT;
		urlstart = inp+8;
	} else if (strncmp(inp, "cont;", 5) == 0) {
		weburl->testtype = WEBTEST_CONT;
		urlstart = inp+5;
	} else if (strncmp(inp, "cont=", 5) == 0) {
		weburl->testtype = WEBTEST_CONT;
		urlstart = gethttpcolumn(inp+5, &weburl->columnname);
	} else if (strncmp(inp, "nocont;", 7) == 0) {
		weburl->testtype = WEBTEST_NOCONT;
		urlstart = inp+7;
	} else if (strncmp(inp, "nocont=", 7) == 0) {
		weburl->testtype = WEBTEST_NOCONT;
		urlstart = gethttpcolumn(inp+7, &weburl->columnname);
	} else if (strncmp(inp, "post;", 5) == 0) {
		weburl->testtype = WEBTEST_POST;
		urlstart = inp+5;
	} else if (strncmp(inp, "post=", 5) == 0) {
		weburl->testtype = WEBTEST_POST;
		urlstart = gethttpcolumn(inp+5, &weburl->columnname);
	} else if (strncmp(inp, "nopost;", 7) == 0) {
		weburl->testtype = WEBTEST_NOPOST;
		urlstart = inp+7;
	} else if (strncmp(inp, "nopost=", 7) == 0) {
		weburl->testtype = WEBTEST_NOPOST;
		urlstart = gethttpcolumn(inp+7, &weburl->columnname);
	} else if (strncmp(inp, "soap;", 5) == 0) {
		weburl->testtype = WEBTEST_SOAP;
		urlstart = inp+5;
	} else if (strncmp(inp, "soap=", 5) == 0) {
		weburl->testtype = WEBTEST_SOAP;
		urlstart = gethttpcolumn(inp+5, &weburl->columnname);
	} else if (strncmp(inp, "nosoap;", 7) == 0) {
		weburl->testtype = WEBTEST_NOSOAP;
		urlstart = inp+7;
	} else if (strncmp(inp, "nosoap=", 7) == 0) {
		weburl->testtype = WEBTEST_NOSOAP;
		urlstart = gethttpcolumn(inp+7, &weburl->columnname);
	} else if (strncmp(inp, "type;", 5) == 0) {
		weburl->testtype = WEBTEST_TYPE;
		urlstart = inp+5;
	} else if (strncmp(inp, "type=", 5) == 0) {
		weburl->testtype = WEBTEST_TYPE;
		urlstart = gethttpcolumn(inp+5, &weburl->columnname);
	} else if (strncmp(inp, "httpstatus;", 11) == 0) {
		weburl->testtype = WEBTEST_STATUS;
		urlstart = strchr(inp, ';') + 1;
	} else if (strncmp(inp, "httpstatus=", 11) == 0) {
		weburl->testtype = WEBTEST_STATUS;
		urlstart = gethttpcolumn(inp+11, &weburl->columnname);
	} else if (strncmp(inp, "httphead;", 9) == 0) {
		weburl->testtype = WEBTEST_HEAD;
		urlstart = strchr(inp, ';') + 1;
	} else if (strncmp(inp, "httphead=", 9) == 0) {
		weburl->testtype = WEBTEST_HEAD;
		urlstart = gethttpcolumn(inp+9, &weburl->columnname);
	} else if (strncmp(inp, "http=", 5) == 0) {
		/* Plain URL test, but in separate column */
		weburl->testtype = WEBTEST_PLAIN;
		urlstart = gethttpcolumn(inp+5, &weburl->columnname);
	} else {
		/* Plain URL test */
		weburl->testtype = WEBTEST_PLAIN;
		urlstart = inp;
	}

	switch (weburl->testtype) {
	  case WEBTEST_PLAIN:
	  case WEBTEST_HEAD:
		  break;

	  case WEBTEST_CONT:
	  case WEBTEST_NOCONT:
	  case WEBTEST_TYPE:
		  expstart = strchr(urlstart, ';');
		  if (expstart) {
			  *expstart = '\0';
			  expstart++;
		  }
		  else {
			  errprintf("content-check, but no content-data in '%s'\n", testspec);
			  weburl->testtype = WEBTEST_PLAIN;
		  }
		  break;

	  case WEBTEST_POST:
	  case WEBTEST_NOPOST:
	  case WEBTEST_SOAP:
	  case WEBTEST_NOSOAP:
		  poststart = strchr(urlstart, ';');
		  if (poststart) {
			  *poststart = '\0';
			  poststart++;

			/* See if "poststart" points to a content-type */
			if (strncasecmp(poststart, "(content-type=", 14) == 0) {
				postcontenttype = poststart+14;
				poststart = strchr(postcontenttype, ')');
				if (poststart) {
					*poststart = '\0';
					poststart++;
				}
			}

			if (poststart) {
			  expstart = strchr(poststart, ';');
			  if (expstart) {
				  *expstart = '\0';
				  expstart++;
			  }
			}

			if ((weburl->testtype == WEBTEST_NOPOST) && (!expstart)) {
			  		errprintf("content-check, but no content-data in '%s'\n", testspec);
			  		weburl->testtype = WEBTEST_PLAIN;
				  }
			  }
		  else {
			  errprintf("post-check, but no post-data in '%s'\n", testspec);
			  weburl->testtype = WEBTEST_PLAIN;
		  }
		  break;

	  case WEBTEST_STATUS:
		okstart = strchr(urlstart, ';');
		if (okstart) {
			*okstart = '\0';
			okstart++;

			notokstart = strchr(okstart, ';');
			if (notokstart) {
				*notokstart = '\0';
				notokstart++;
			}
		}

		if (okstart && (strlen(okstart) == 0)) okstart = NULL;
		if (notokstart && (strlen(notokstart) == 0)) notokstart = NULL;

		if (!okstart && !notokstart) {
			errprintf("HTTP status check, but no OK/not-OK status codes in '%s'\n", testspec);
			weburl->testtype = WEBTEST_PLAIN;
		}

		if (okstart) weburl->okcodes = strdup(okstart);
		if (notokstart) weburl->badcodes = strdup(notokstart);
	}

	if (poststart) getescapestring(poststart, &weburl->postdata, NULL);
	if (postcontenttype) getescapestring(postcontenttype, &weburl->postcontenttype, NULL);
	if (expstart)  getescapestring(expstart, &weburl->expdata, NULL);

	if (obeybbproxysyntax) {
		/*
		 * Ye olde Big Brother syntax for using a proxy on per-URL basis.
		 */
		p = strstr(urlstart, "/http://");
		if (!p)
			p = strstr(urlstart, "/https://");
		if (p) {
			proxystart = urlstart;
			urlstart = (p+1);
			*p = '\0';
		}
	}

	parse_url(urlstart, weburl->desturl);
	if (proxystart) {
		if (weburl == &weburlbuf) {
			/* We use our own static buffers */
			weburl->proxyurl = &proxyurlbuf;
		}
		else {
			/* User allocated buffers */
			weburl->proxyurl = (urlelem_t *)malloc(sizeof(urlelem_t));
		}

		parse_url(proxystart, weburl->proxyurl);
	}

	xfree(inp);

	return weburl->desturl->origform;
}

/*
 * The canonical URL with the forced target address put back after the host:
 * "https://host/path" becomes "https://host=1.2.3.4/path". Several tests that
 * share one URL but force different addresses (the dual-stack case in
 * issue #958) then get distinct status labels, and distinct RRD files --
 * xymond/rrd/do_net.c keys the http RRD on this one token, up to the first
 * space. The forced address is already parsed into desturl->ip; an address that
 * came from DNS has ipforced == 0 and is left off, so a plain test's label and
 * RRD key are byte-for-byte unchanged. No credentials reach the result: the
 * canonical url carries none, decode_url() keeps them in desturl->auth. The
 * caller owns the returned string and frees it with xfree(); it is always a
 * fresh allocation, a copy of url when there is nothing to insert.
 */
char *urlwithforcedip(char *url, urlelem_t *desturl)
{
	char *hostpos, *afterhost, *schemesep, *result;
	size_t prefixlen;

	if (!desturl || !desturl->ipforced || !desturl->ip || !desturl->host) return strdup(url);

	schemesep = strstr(url, "://");
	hostpos = strstr(schemesep ? schemesep + 3 : url, desturl->host);
	if (!hostpos) return strdup(url);	/* host not literally in the URL; leave it */
	afterhost = hostpos + strlen(desturl->host);
	/* Put the forced address after a ":port", not between the host and its
	 * port: an IPv6 address inserted before the port would run into it and
	 * read as a different, valid address (issue #958). */
	if (*afterhost == ':') {
		char *p = afterhost + 1;
		while ((*p >= '0') && (*p <= '9')) p++;
		if (p > afterhost + 1) afterhost = p;
	}

	prefixlen = afterhost - url;
	result = (char *)malloc(strlen(url) + 1 + strlen(desturl->ip) + 1);
	memcpy(result, url, prefixlen);
	result[prefixlen] = '\0';
	strcat(result, "=");
	strcat(result, desturl->ip);
	strcat(result, afterhost);
	return result;
}

/*
 * Release what decode_url() allocated into a caller-provided weburl_t: the
 * two urlelem_t blocks and the strings hung off them, and the strings pulled
 * out of the test spec. Use it only on a weburl_t that decode_url() filled
 * through the buffer the caller passed in -- not the static one it falls back
 * to when called with a NULL argument, whose storage it reuses across calls.
 */
static void free_urlelem(urlelem_t *u)
{
	/*
	 * scheme is a string literal on every branch but the generic one, so it
	 * is not freed; and on a parse error the other fields are still the ""
	 * sentinels set at entry, not allocations, so there is nothing to free.
	 */
	if (u->parseerror) return;

	if (u->origform)   xfree(u->origform);
	if (u->schemeopts) xfree(u->schemeopts);
	if (u->host)       xfree(u->host);
	if (u->ip)         xfree(u->ip);
	if (u->auth)       xfree(u->auth);
	if (u->relurl)     xfree(u->relurl);
}

void free_weburl(weburl_t *weburl)
{
	if (weburl == NULL) return;

	if (weburl->desturl) {
		free_urlelem(weburl->desturl);
		xfree(weburl->desturl);
	}
	if (weburl->proxyurl) {
		free_urlelem(weburl->proxyurl);
		xfree(weburl->proxyurl);
	}
	if (weburl->columnname)      xfree(weburl->columnname);
	if (weburl->postcontenttype) xfree(weburl->postcontenttype);
	if (weburl->postdata)        xfree(weburl->postdata);
	if (weburl->expdata)         xfree(weburl->expdata);
	if (weburl->okcodes)         xfree(weburl->okcodes);
	if (weburl->badcodes)        xfree(weburl->badcodes);
}
 
