/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Linker script for the UML/arm64 vDSO.
 *
 * Deliberately minimal. The only thing UML's guest actually needs from a vDSO
 * is __kernel_rt_sigreturn (see arch/arm64/um/signal.c). Under the linoxs host
 * it has the clock functions too: there a system call leaves a virtual
 * machine, which costs some 60 times as much as reading the counter.
 */

#include <asm/page.h>
#ifdef CONFIG_GENERIC_GETTIMEOFDAY
#include <asm/vdso.h>
#include <vdso/datapage.h>
#endif

OUTPUT_FORMAT("elf64-littleaarch64", "elf64-bigaarch64", "elf64-littleaarch64")
OUTPUT_ARCH(aarch64)

SECTIONS
{
#ifdef CONFIG_GENERIC_GETTIMEOFDAY
	VDSO_VVAR_SYMS
#endif

	/*
	 * The vDSO is mapped as a single page by arch_setup_additional_pages(),
	 * so everything must fit below PAGE_SIZE. PAGE_SIZE, not 4096: on a
	 * 16K-page host the guest's page size is 16K too.
	 */
	. = SIZEOF_HEADERS;

	.hash		: { *(.hash) }			:text
	.gnu.hash	: { *(.gnu.hash) }
	.dynsym		: { *(.dynsym) }
	.dynstr		: { *(.dynstr) }
	.gnu.version	: { *(.gnu.version) }
	.gnu.version_d	: { *(.gnu.version_d) }
	.gnu.version_r	: { *(.gnu.version_r) }

	.note		: { *(.note.*) }		:text	:note

	.dynamic	: { *(.dynamic) }		:text	:dynamic

	.eh_frame_hdr	: { *(.eh_frame_hdr) }		:text	:eh_frame_hdr
	.eh_frame	: { KEEP (*(.eh_frame)) }	:text

	.rodata		: { *(.rodata*) }		:text

	.text		: { *(.text*) }			:text	=0xd503201f

	/DISCARD/	: {
		*(.data .data.* .gnu.linkonce.d.* .sdata*)
		*(.bss .sbss .dynbss .dynsbss)
		*(.note.GNU-stack)
		*(.comment)
	}
}

PHDRS
{
	text		PT_LOAD		FLAGS(5) FILEHDR PHDRS;	/* PF_R|PF_X */
	dynamic		PT_DYNAMIC	FLAGS(4);		/* PF_R */
	note		PT_NOTE		FLAGS(4);		/* PF_R */
	eh_frame_hdr	PT_GNU_EH_FRAME;
}

VERSION
{
	LINUX_2.6.39 {
	global:
		__kernel_rt_sigreturn;
#ifdef CONFIG_GENERIC_GETTIMEOFDAY
		__kernel_gettimeofday;
		__kernel_clock_gettime;
		__kernel_clock_getres;
#endif
	local: *;
	};
}
