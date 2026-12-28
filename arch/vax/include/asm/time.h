/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_VAX_TIME_H
#define _ASM_VAX_TIME_H

/* The microsecond counter; __delay() needs it. */
void start_counter(void);
/* todr.c: keep the date for the next start */
void remember_day(void);

#endif /* _ASM_VAX_TIME_H */
