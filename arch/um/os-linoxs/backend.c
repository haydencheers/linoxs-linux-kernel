// SPDX-License-Identifier: GPL-2.0
/*
 * The userspace backend under the linoxs host. On Linux this is the seccomp
 * or ptrace stub process (os-Linux/skas). Under linoxs it will be the
 * Hypervisor.framework backend (M3). Until then there is no userspace:
 * creating a user address space fails, so exec of init fails and the kernel
 * panics with "No working init found" -- which is exactly the M2 exit test.
 */
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/panic.h>
#include <linux/stddef.h>
#include <mm_id.h>
#include <os.h>
#include <registers.h>
#include <skas.h>

int start_userspace(struct mm_id *mm_id)
{
	return -ENOSYS;
}

void userspace(struct uml_pt_regs *regs)
{
	panic("linoxs: no userspace backend yet (M3)");
}

int map(struct mm_id *mm_idp, unsigned long virt, unsigned long len, int prot,
	int phys_fd, unsigned long long offset)
{
	return -ENOSYS;
}

int unmap(struct mm_id *mm_idp, unsigned long addr, unsigned long len)
{
	return -ENOSYS;
}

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

int syscall_stub_free_slots(struct mm_id *mm_idp)
{
	return 0;
}

int is_skas_winch(int pid, int fd, void *data)
{
	return 0;
}
