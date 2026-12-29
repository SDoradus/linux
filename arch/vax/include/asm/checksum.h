/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_CHECKSUM_H
#define _ASM_VAX_CHECKSUM_H

#include <linux/linkage.h>

/* lib/checksum.S */
asmlinkage unsigned int do_csum(const unsigned char *buff, int len);
#define do_csum do_csum

#include <asm-generic/checksum.h>

#endif /* _ASM_VAX_CHECKSUM_H */
