// SPDX-License-Identifier: GPL-2.0
/*
 * The few libc functions arch/um kernel code calls directly (not through
 * os.h): printf/puts for --version, --help, --showconfig and kmsg_dump,
 * exit for early fatal errors, and sbrk(0) to find the end of the image.
 * Under the linoxs host there is no libc in the kernel image, so they are
 * provided here on top of the host's downcalls.
 */
#include <linux/kernel.h>
#include <linux/stdarg.h>
#include <linux/string.h>
#include <os.h>
#include <linoxs/os_linoxs.h>

/* Same names and types as libc, so existing callers link unchanged. */
int printf(const char *fmt, ...);
int puts(const char *s);
void *sbrk(long increment);
void linoxs_exit(int code) __attribute__((noreturn));

int printf(const char *fmt, ...)
{
	char buf[1024];
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vscnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	return os_write_file(1, buf, n);
}

int puts(const char *s)
{
	int n = os_write_file(1, s, strlen(s));

	if (n < 0)
		return n;
	return os_write_file(1, "\n", 1) < 0 ? -1 : n + 1;
}

/*
 * exit(): the kernel forbids a function with that name
 * (scripts/check-function-names.sh), so callers are built with
 * -Dexit=linoxs_exit (arch/um/kernel/Makefile).
 */
void linoxs_exit(int code)
{
	os_host_exit(code);
}

/* Only sbrk(0) is used: the first free address after the loaded image. */
void *sbrk(long increment)
{
	if (increment)
		return (void *)-1L;
	return (void *)os_brk_start();
}
