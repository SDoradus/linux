/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_CACHEFLUSH_H
#define _ASM_VAX_CACHEFLUSH_H

/*
 * The caches are physical, write through, and see DMA. Only the processor's
 * instruction buffer can be out of date, and REI empties it.
 */
void flush_icache_range(unsigned long start, unsigned long end);
#define flush_icache_range flush_icache_range

#include <asm-generic/cacheflush.h>

#endif /* _ASM_VAX_CACHEFLUSH_H */
