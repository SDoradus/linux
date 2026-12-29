// SPDX-License-Identifier: GPL-2.0
#include <linux/export.h>
#include <linux/types.h>
#include <asm/div64.h>

/*
 * EDIV divides 64 by 32 bits, signed, if the quotient fits in 31. So divide in
 * two steps, of which the second has a remainder on top and works on half of
 * the number, to stay clear of the sign.
 */
uint32_t __div64_32(uint64_t *n, uint32_t base)
{
	uint32_t high = *n >> 32, low = *n;
	uint32_t q_high, q, rem;
	uint64_t half;

	if ((int32_t)base < 0) {
		/* One bit at a time: rare */
		uint64_t r = *n;
		uint64_t res = 0;
		int bit;

		for (bit = 32; bit >= 0; bit--) {
			if (r >> bit >= base) {
				r -= (uint64_t)base << bit;
				res |= 1ULL << bit;
			}
		}
		*n = res;
		return r;
	}

	q_high = 0;
	rem = high;
	if (high >= base) {
		q_high = high / base;
		rem = high % base;
	}

	half = ((uint64_t)rem << 32 | low) >> 1;
	asm("ediv %2,%3,%0,%1" : "=&g" (q), "=&g" (rem)
	    : "g" (base), "r" (half) : "cc");
	q <<= 1;
	rem = (rem << 1) | (low & 1);
	if (rem >= base) {
		rem -= base;
		q++;
	}
	*n = (uint64_t)q_high << 32 | q;
	return rem;
}
EXPORT_SYMBOL(__div64_32);
