/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_TIMEX_H
#define _ASM_VAX_TIMEX_H

/*
 * The microsecond counter is the finest clock there is. The random number
 * generator collects its low bits from interrupts and at the start.
 */
typedef unsigned long cycles_t;

cycles_t get_cycles(void);
#define get_cycles get_cycles

#endif /* _ASM_VAX_TIMEX_H */
