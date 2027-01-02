/*----------------------------------------------------------------------------*/
/* Xymon client message processor: readers for the tools' own output.         */
/*                                                                            */
/* This program is released under the GNU General Public License (GPL),       */
/* version 2. See the file "COPYING" for details.                             */
/*                                                                            */
/*----------------------------------------------------------------------------*/

/*
 * #included by xymond_client.c before the per-OS handlers, which use them.
 * Not static: a handler that does not use one yet must not make the build
 * warn about it.
 */

/*
 * Readers for native tool output (#1066): the client sends what the tool
 * prints, and the backend takes its figures from it here. Each reads one line
 * at a time, never past its end, and returns -1 when no line has the figure:
 * the backend then falls back to what it read before.
 */

/* The unsigned value 0..LLONG_MAX at *pp; -1 if there is none, or if it does
   not fit. On success, *pp is left after it, for the caller to check what
   follows. */
static long long parse_uint(char **pp)
{
	char *end;
	long long v;

	if ((**pp < '0') || (**pp > '9')) return -1;
	errno = 0;
	v = strtoll(*pp, &end, 10);
	if (errno == ERANGE) return -1;
	*pp = end;
	return v;
}

/* The end of the line at p: only blanks before the newline or the string end. */
static int line_ends(char *p)
{
	p += strspn(p, " \t\r");
	return ((*p == '\n') || (*p == '\0'));
}

/* "vmstat -s" (the BSDs): a line "<number> <label>", the label matched whole,
   so "pages free" is not "pages freed by daemon". */
long long vmstat_s_value(char *s, const char *label)
{
	size_t len = strlen(label);
	char *ln;

	for (ln = s; ln && *ln; ln = strchr(ln, '\n'), ln = (ln ? ln+1 : NULL)) {
		char *p = ln + strspn(ln, " \t");
		long long v = parse_uint(&p);

		if (v < 0) continue;
		if ((*p != ' ') && (*p != '\t')) continue;	/* the "<number> <label>" blank is required */
		p += strspn(p, " \t");
		if ((strncmp(p, label, len) == 0) && line_ends(p + len)) return v;
	}
	return -1;
}

/* "sysctl NAME...": a line "NAME=value" (OpenBSD), "NAME = value" (NetBSD) or
   "NAME: value" (FreeBSD), the name matched whole, so "hw.physmem" is not
   "hw.physmem64", and the value a whole number. */
long long sysctl_value(char *s, const char *name)
{
	size_t len = strlen(name);
	char *ln;

	for (ln = s; ln && *ln; ln = strchr(ln, '\n'), ln = (ln ? ln+1 : NULL)) {
		char *p;
		long long v;

		if (strncmp(ln, name, len) != 0) continue;
		p = ln + len;
		p += strspn(p, " \t");
		if ((*p != '=') && (*p != ':')) continue;
		p++;
		p += strspn(p, " \t");
		v = parse_uint(&p);
		if ((v >= 0) && line_ends(p)) return v;
	}
	return -1;
}

/* A vmstat table (Solaris, AIX): the value in the column whose
   heading is NAME, on the last row of numbers. The heading row is the last
   one, before that row, where NAME stands as a word of its own and the first
   word is not a number; the row must have as many words as the heading.
   Only a whole, non-negative number is returned. */
long long vmstat_column(char *s, const char *name)
{
	size_t len = strlen(name);
	int col = -1, ncols = 0;
	long long result = -1;
	char *ln;

	for (ln = s; ln && *ln; ln = strchr(ln, '\n'), ln = (ln ? ln+1 : NULL)) {
		char *w = ln + strspn(ln, " \t");
		int n = 0, at = -1, numeric = ((*w >= '0') && (*w <= '9'));
		long long v = -1;

		while (*w && (*w != '\n') && (*w != '\r')) {
			size_t wl = strcspn(w, " \t\r\n");

			if (!numeric && (wl == len) && (strncmp(w, name, len) == 0)) at = n;
			if (numeric && (n == col)) {
				char *p = w;

				v = parse_uint(&p);
				if (p != w + wl) v = -1;
			}
			n++;
			w += wl;
			w += strspn(w, " \t");
		}

		if (at >= 0) { col = at; ncols = n; }
		else if (numeric && (col >= 0)) result = ((n == ncols) ? v : -1);
	}
	return result;
}
