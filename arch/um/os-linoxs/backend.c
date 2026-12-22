// SPDX-License-Identifier: GPL-2.0
/*
 * The userspace backend under the linoxs host: Linux processes run at EL0 in
 * a Hypervisor.framework VM (host/os-darwin/vm.c), not in seccomp/ptrace
 * stub processes (os-Linux/skas). This file is the kernel half: it keeps
 * UML's userspace() loop and turns map/unmap into edits of the process's
 * shadow stage-1 tables (decision 0002, option (a)).
 *
 * mm_id->pid holds the VM address-space id. UML's own uses of that field
 * stay correct: os_kill_ptraced_process() destroys the address space and
 * os_alarm_process() kicks the running vCPU (host/os-darwin/process.c).
 */
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/limits.h>
#include <linux/mutex.h>
#include <linux/panic.h>
#include <linux/printk.h>
#include <linux/rcupdate.h>
#include <linux/signal.h>
#include <linux/sched.h>
#include <linux/stddef.h>
#include <asm/tlbflush.h>
#include <as-layout.h>
#include <kern_util.h>
#include <mem.h>
#include <mm_id.h>
#include <os.h>
#include <registers.h>
#include <skas.h>
#include <sysdep/ptrace.h>
#include <sysdep/ptrace_user.h>
#include <linoxs/os_linoxs.h>

static int vm_ready;

int start_userspace(struct mm_id *mm_id)
{
	static DEFINE_MUTEX(init_lock);
	int id, err;

	if (!smp_load_acquire(&vm_ready)) {
		guard(mutex)(&init_lock);
		if (!vm_ready) {
			unsigned long long offset;
			int fd = phys_mapping(0, &offset);

			err = os_vm_init(fd, physmem_size + um_window_size);
			if (err) {
				printk(KERN_ERR "linoxs: creating the VM failed: %d\n", err);
				return err;
			}
			smp_store_release(&vm_ready, 1);
		}
	}
	id = os_vm_as_create();
	if (id < 0)
		return id;
	mm_id->pid = id;
	return id;
}

int map(struct mm_id *mm_idp, unsigned long virt, unsigned long len, int prot,
	int phys_fd, unsigned long long offset)
{
	return os_vm_map(mm_idp->pid, virt, len, prot, offset);
}

int unmap(struct mm_id *mm_idp, unsigned long addr, unsigned long len)
{
	return os_vm_unmap(mm_idp->pid, addr, len);
}

/* A synchronous exception that is not a page fault: deliver it the way
 * os-Linux delivered the host's signal for it. */
static void relay(int sig, int code, struct uml_pt_regs *regs)
{
	kernel_siginfo_t si = {};

	si.si_signo = sig;
	si.si_code = code;
	if (sig != SIGBUS)
		regs->faultinfo.addr = UPT_IP(regs);
	relay_signal(sig, (struct siginfo *)&si, regs, NULL);
}

void userspace(struct uml_pt_regs *regs)
{
	int sig;

	/* Handle any immediate reschedules or signals */
	interrupt_end();

	while (1) {
		struct mm_id *mm_id = current_mm_id();

		/*
		 * The way to user space holds no RCU reference: say so each
		 * time. Otherwise a CPU busy with system calls is only seen
		 * to be quiescent when a tick happens to hit user code, and
		 * memory freed by RCU (page tables) piles up meanwhile.
		 */
		rcu_note_context_switch(false);

		/* Other CPUs changing this address space look at this to
		 * see whom they affect; no sleeping until we left. */
		um_enter_user_mm(current->mm);
		current_mm_sync();

		sig = os_vm_run(mm_id->pid, regs);
		um_leave_user_mm();
		if (sig < 0) {
			printk(KERN_ERR "%s - os_vm_run failed: %d\n", __func__, sig);
			fatal_sigsegv();
		}

		regs->is_user = 1;
		UPT_SYSCALL_NR(regs) = -1; /* Assume: It's not a syscall */

		switch (sig) {
		case 0:		/* interrupted: the handler already ran */
			break;
		case SIGSYS:
			handle_syscall(regs);
			/* Plan P.8 spike: a call taken from the queue, with a
			 * signal or other work to do before user space: the
			 * program stops where it waits, and these become its
			 * real registers. Nothing without LINOXS_QUEUE=1. */
			if (read_thread_flags() & (_TIF_SIGPENDING | _TIF_NOTIFY_SIGNAL |
						   _TIF_NOTIFY_RESUME | _TIF_SYSCALL_TRACE |
						   _TIF_SYSCALL_AUDIT | _TIF_MEMDIE))
				os_vm_settle(regs, 1);
			break;
		case SIGSEGV:
			/* As os-Linux does with full fault info: segv_handler
			 * sends non-fixable faults to bad_segv and the rest
			 * to segv() with these regs. */
			segv_handler(SIGSEGV, NULL, regs, NULL);
			break;
		case SIGTRAP:
			relay(SIGTRAP, TRAP_BRKPT, regs);
			break;
		case SIGBUS:
			relay(SIGBUS, BUS_ADRALN, regs);
			break;
		case SIGFPE:
			relay(SIGFPE, FPE_FLTINV, regs);
			break;
		case SIGILL:
			relay(SIGILL, ILL_ILLOPC, regs);
			break;
		default:
			printk(KERN_ERR "%s - unexpected exit %d\n", __func__, sig);
			fatal_sigsegv();
		}
		interrupt_end();

		/* Avoid -ERESTARTSYS handling in host */
		if (PT_SYSCALL_NR_OFFSET != PT_SYSCALL_RET_OFFSET)
			PT_SYSCALL_NR(regs->gp) = -1;
	}
}

/* No stub process, so no stub syscalls to batch: map and unmap above take
 * effect at once (the host queues the TLB invalidations). */
int syscall_stub_flush(struct mm_id *mm_idp)
{
	return 0;
}

struct stub_syscall *syscall_stub_alloc(struct mm_id *mm_idp)
{
	return NULL;
}

void syscall_stub_dump_error(struct mm_id *mm_idp)
{
}

/* trap.c asks how many more pages it may map along with one that faulted;
 * there is no batch to fill here, so as many as it likes. */
int syscall_stub_free_slots(struct mm_id *mm_idp)
{
	return INT_MAX;
}

int is_skas_winch(int pid, int fd, void *data)
{
	return 0;
}
