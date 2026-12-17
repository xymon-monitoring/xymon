/* SPDX-License-Identifier: GPL-2.0-or-later                                  */
/*
 * tests/analysis/native-readers-harness.c
 *
 * Builds xymond/client/readers.c on its own and checks what each reader
 * returns, on real lines of "vmstat -s" and "sysctl" and on the formatting
 * variation they can arrive with. Run by tests/analysis/native-readers.sh,
 * under AddressSanitizer and UBSan where the compiler has them, so a read past
 * the end of a line is caught.
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>

#include "../../xymond/client/readers.c"

static int fails;

static void check(const char *what, long long got, long long want)
{
	if (got != want) { printf("FAIL %s: got %lld, want %lld\n", what, got, want); fails++; }
	else printf("ok   %s: %lld\n", what, got);
}

/* The readers take a writable string, as xymond_client hands them one. */
static long long vs(const char *text, const char *label)
{
	char *s = strdup(text); long long v = vmstat_s_value(s, label); free(s); return v;
}
static long long sc(const char *text, const char *name)
{
	char *s = strdup(text); long long v = sysctl_value(s, name); free(s); return v;
}

int main(void)
{
	/* vmstat -s: real lines (OpenBSD 8.0, NetBSD 11.1) */
	check("vmstat -s, bytes per page", vs("       4096 bytes per page\n     966007 pages free\n", "bytes per page"), 4096);
	check("vmstat -s, a label further down", vs("       4096 bytes per page\n     966007 pages free\n", "pages free"), 966007);
	check("vmstat -s, a longer label first", vs("          7 pages freed by pagedaemon\n     966007 pages free\n", "pages free"), 966007);
	check("vmstat -s, a label with more after it", vs("7 pages free extra\n9 pages free\n", "pages free"), 9);
	check("vmstat -s, no blank between number and label", vs("7pages free\n", "pages free"), -1);
	check("vmstat -s, a no-blank line does not mask a good one", vs("7pages free\n9 pages free\n", "pages free"), 9);
	check("vmstat -s, CR/LF, tabs, blank lines", vs("\n\t  7\tpages free   \r\n\n", "pages free"), 7);
	check("vmstat -s, no final newline", vs("99 pages free", "pages free"), 99);
	check("vmstat -s, a repeated label: the first", vs("1 pages free\n2 pages free\n", "pages free"), 1);
	check("vmstat -s, a number and its label on two lines", vs("7\npages free\n", "pages free"), -1);
	check("vmstat -s, a number too large", vs("9223372036854775808 pages free\n", "pages free"), -1);
	check("vmstat -s, a negative number", vs("-5 pages free\n", "pages free"), -1);
	check("vmstat -s, absent", vs("4096 bytes per page\n", "pages free"), -1);

	/* sysctl: OpenBSD "=", NetBSD " = ", FreeBSD ": " */
	check("sysctl, OpenBSD", sc("hw.physmem=6425522176\n", "hw.physmem"), 6425522176LL);
	check("sysctl, NetBSD", sc("hw.physmem64 = 6441902080\n", "hw.physmem64"), 6441902080LL);
	check("sysctl, FreeBSD", sc("hw.physmem: 6395994112\n", "hw.physmem"), 6395994112LL);
	check("sysctl, a longer name first", sc("hw.physmem64=1\nhw.physmem=2\n", "hw.physmem"), 2);
	check("sysctl, CR/LF and blanks", sc("hw.physmem \t=  1073741824\r\n", "hw.physmem"), 1073741824LL);
	check("sysctl, no final newline", sc("hw.physmem=9", "hw.physmem"), 9);
	check("sysctl, characters after the number", sc("hw.physmem=1073741824x\n", "hw.physmem"), -1);
	check("sysctl, a word after the number", sc("hw.physmem=1073741824 bytes\n", "hw.physmem"), -1);
	check("sysctl, a bad line, then a good one", sc("hw.physmem=1 bytes\nhw.physmem=3\n", "hw.physmem"), 3);
	check("sysctl, the name not at the start", sc(" hw.physmem=9\n", "hw.physmem"), -1);
	check("sysctl, a number too large", sc("hw.physmem=9223372036854775808\n", "hw.physmem"), -1);
	check("sysctl, absent", sc("hw.pagesize=4096\n", "hw.physmem"), -1);

	return fails ? 1 : 0;
}
