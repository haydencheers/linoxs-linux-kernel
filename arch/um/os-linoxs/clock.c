// SPDX-License-Identifier: GPL-2.0
/*
 * The time of day after the Mac's sleep.
 *
 * Our clocksource stands still while the Mac sleeps, so the time of day would
 * be behind from then on. The host tells us of a sleep (os_slept_fd), and we
 * take the time from it anew, as at boot. CLOCK_MONOTONIC goes on where it
 * was, as Linux has it; CLOCK_BOOTTIME too, which should count the sleep:
 * only suspend code can add to that.
 */
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/timekeeping.h>
#include <linux/workqueue.h>
#include <irq_kern.h>
#include <os.h>
#include <linoxs/os_linoxs.h>

static int slept_fd = -1;

static void slept_work(struct work_struct *w)
{
	struct timespec64 now = ns_to_timespec64(os_persistent_clock_emulation());

	if (do_settimeofday64(&now))
		pr_warn("linoxs: cannot set the time after the Mac's sleep\n");
	else
		pr_info("linoxs: the Mac has slept; the time is taken from it again\n");
}
static DECLARE_WORK(slept, slept_work);

static irqreturn_t slept_irq(int irq, void *unused)
{
	char buf[16];

	while (os_read_file(slept_fd, buf, sizeof(buf)) > 0)
		;
	queue_work(system_highpri_wq, &slept);
	return IRQ_HANDLED;
}

static int __init clock_init(void)
{
	slept_fd = os_slept_fd();
	if (slept_fd < 0 ||
	    um_request_irq(UM_IRQ_ALLOC, slept_fd, IRQ_READ, slept_irq, 0,
			   "mac-slept", &slept) < 0)
		pr_warn("linoxs: the time will be behind after the Mac's sleep\n");
	return 0;
}
late_initcall(clock_init);
