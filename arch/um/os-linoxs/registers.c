// SPDX-License-Identifier: GPL-2.0
/*
 * arm64 register and CPU-feature state that os-Linux derived from the host
 * process (ptrace, auxv, the seccomp stub). Under the linoxs host these are
 * kernel-side definitions; the M3 HVF backend fills in the real values.
 */
#include <linux/kernel.h>
#include <linux/printk.h>
#include <linux/string.h>
#include <asm/ptrace.h>
#include <arch.h>
#include <longjmp.h>
#include <registers.h>
#include <skas.h>
#include <sysdep/archsetjmp.h>
#include <sysdep/ptrace.h>
#include <linoxs/hostabi.h>

/* Size of the guest FP/SIMD state: FPSIMD only for now (no SVE). */
unsigned long host_fp_size = sizeof(struct user_fpsimd_state);

/* There is no seccomp stub under linoxs. */
int using_seccomp;

/* AT_HWCAP/AT_HWCAP2/AT_PLATFORM for guest processes. Zero means "baseline
 * ARMv8.0"; M3 must report what the vCPU really offers. */
long elf_aux_hwcap;
long elf_aux_hwcap2;
char *elf_aux_platform;

/* Registers a new process starts from (os-Linux captured these from a
 * freshly forked host process). */
void get_safe_registers(unsigned long *regs, unsigned long *fp_regs)
{
	memset(regs, 0, sizeof(unsigned long) * MAX_REG_NR);
	if (fp_regs)
		memset(fp_regs, 0, host_fp_size);
}

/* Same as arch/arm64/um/os-Linux/registers.c: a jmp_buf's PC is its x30. */
unsigned long get_thread_reg(int reg, jmp_buf *buf)
{
	switch (reg) {
	case HOST_PC:
		return buf[0]->__x30;
	case HOST_SP:
		return buf[0]->__sp;
	case HOST_X29:
		return buf[0]->__x29;
	default:
		printk(KERN_ERR "get_thread_reg - unknown register %d\n", reg);
		return 0;
	}
}

/* Kernel-mode fault fixup: resume at target. The host passes the signal
 * context as a struct linoxs_sigctx and copies pc back (decision 0003). */
void mc_set_rip(void *mc, void *target)
{
	((struct linoxs_sigctx *)mc)->pc = (unsigned long)target;
}
