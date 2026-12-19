// SPDX-License-Identifier: GPL-2.0
/*
 * linoxs: the kernel image's entry point. The macOS host loader calls it
 * once, before anything else in the kernel runs, to exchange tables: the
 * host's downcalls (os.h, implemented in Darwin C) for the kernel's upcalls.
 * Afterwards the host calls linux_main() through the upcall table, exactly
 * as os-Linux/main.c does on Linux.
 */
#include <linux/cache.h>
#include <linux/kernel.h>
#include <linux/panic.h>
#include <linux/printk.h>
#include <linoxs/hostabi.h>

extern const struct linoxs_downcalls *linoxs_down;
extern const struct linoxs_upcalls linoxs_upcalls;

/* Where uml_curr_cpu() finds the CPU number (shared/smp.h). */
unsigned long linoxs_cpu_tsd_offset __ro_after_init;

int linoxs_kernel_entry(const struct linoxs_downcalls *down,
			const struct linoxs_upcalls **up_out)
{
	if (!down || down->version != LINOXS_HOSTABI_VERSION)
		return -1;
	linoxs_down = down;
	linoxs_cpu_tsd_offset = down->os_cpu_tsd_offset();
	*up_out = &linoxs_upcalls;
	return 0;
}

/* Upcalls cannot be variadic (decision 0003): the host passes a string. */
void linoxs_printk_str(const char *msg)
{
	printk("%s", msg);
}

void linoxs_panic_str(const char *msg)
{
	panic("%s", msg);
}
