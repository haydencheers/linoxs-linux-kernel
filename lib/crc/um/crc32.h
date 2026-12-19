/* SPDX-License-Identifier: GPL-2.0 */
/*
 * CRC32 and CRC32C with the CPU's instructions, for UML on an arm64 Mac:
 * every Apple chip that linoxs runs on has them. ext4 computes one for each
 * change of its metadata, over whole 4 KiB bitmaps.
 */
#ifndef _LIB_CRC_UM_CRC32_H
#define _LIB_CRC_UM_CRC32_H

#include <linux/unaligned.h>

#define UM_CRC(insn, reg, crc, v)					\
	asm(".arch_extension crc\n\t" insn " %w0, %w0, %" reg "1"	\
	    : "+r" (crc) : "r" (v))

#define UM_CRC32(name, i)						\
static inline u32 name(u32 crc, const u8 *p, size_t len)		\
{									\
	for (; len >= 8; p += 8, len -= 8)				\
		UM_CRC(i "x", "x", crc, get_unaligned_le64(p));		\
	if (len & 4) {							\
		UM_CRC(i "w", "w", crc, get_unaligned_le32(p));		\
		p += 4;							\
	}								\
	if (len & 2) {							\
		UM_CRC(i "h", "w", crc, (u32)get_unaligned_le16(p));	\
		p += 2;							\
	}								\
	if (len & 1)							\
		UM_CRC(i "b", "w", crc, (u32)*p);			\
	return crc;							\
}

UM_CRC32(crc32_le_arch, "crc32")
UM_CRC32(crc32c_arch, "crc32c")

static inline u32 crc32_be_arch(u32 crc, const u8 *p, size_t len)
{
	return crc32_be_base(crc, p, len);
}

static inline u32 crc32_optimizations_arch(void)
{
	return CRC32_LE_OPTIMIZATION | CRC32C_OPTIMIZATION;
}

#endif
