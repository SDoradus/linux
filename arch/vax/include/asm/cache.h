/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_CACHE_H
#define _ASM_VAX_CACHE_H

/*
 * The CVAX reads 8 bytes at a time into its caches, which follow what devices
 * write to memory. So this is only a unit to keep things together.
 */
#define L1_CACHE_SHIFT	4
#define L1_CACHE_BYTES	(1 << L1_CACHE_SHIFT)

#endif /* _ASM_VAX_CACHE_H */
