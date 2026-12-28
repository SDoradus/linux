// SPDX-License-Identifier: GPL-2.0
/*
 * The instructions that the MicroVAX processors leave to software: packed
 * decimal arithmetic, EDITPC, CRC, MATCHC, MOVTC and MOVTUC.
 *
 * The processor decodes the operands, pushes them on the program's stack and
 * goes to the user page, which comes here with CHMK. All of it is then as if
 * the instruction had just been executed, or had caused a fault. Unlike real
 * ones, these do not stop half way with "first part done" for a page fault or
 * an interrupt; the kernel handles both in between. Only a fatal signal ends
 * them early, others wait.
 *
 * A program can also go to the user page by itself, with anything on its stack.
 */
#include <linux/bitops.h>
#include <linux/mm.h>
#include <linux/pagemap.h>
#include <linux/ptrace.h>
#include <linux/sched/signal.h>
#include <linux/uaccess.h>
#include <asm/traps.h>
#include <asm/vaxregs.h>

/* What the processor pushes */
struct frame {
	u32 opcode;
	u32 pc;
	u32 operand[8];		/* values, or addresses of what is in memory */
	u32 next_pc;
	u32 psl;
};

struct emulation {
	u32 *r;			/* the program's registers, r0 to sp */
	u32 cc;			/* its condition codes, */
	u32 traps;		/* and PSL_DV and PSL_IV if it wants these traps */
	int signal, code;	/* the first thing to go wrong */
	unsigned long address;
};

static void fail(struct emulation *e, int signal, int code, unsigned long address)
{
	if (e->signal)
		return;
	e->signal = signal;
	e->code = code;
	e->address = address;
}

static void reserved_operand(struct emulation *e)
{
	fail(e, SIGILL, ILL_ILLOPN, 0);
}

static void bad_address(struct emulation *e, unsigned long address)
{
	int code = SEGV_MAPERR;

	mmap_read_lock(current->mm);
	if (vma_lookup(current->mm, address))
		code = SEGV_ACCERR;
	mmap_read_unlock(current->mm);
	fail(e, SIGSEGV, code, address);
}

/*
 * A program can make some of these take very long. All loops fetch or store
 * something, and end after fail(), so this is the place to see to that.
 */
static bool cannot_go_on(struct emulation *e)
{
	cond_resched();
	if (fatal_signal_pending(current))
		fail(e, SIGKILL, SI_KERNEL, 0);
	return e->signal;
}

static void fetch(struct emulation *e, void *to, u32 from, u32 n)
{
	unsigned long left;

	if (cannot_go_on(e)) {
		memset(to, 0, n);
		return;
	}
	left = copy_from_user(to, (const void __user *)from, n);
	if (left) {
		memset(to, 0, n);
		bad_address(e, from + n - left);
	}
}

static u8 fetch_byte(struct emulation *e, u32 from)
{
	u8 byte;

	fetch(e, &byte, from, 1);
	return byte;
}

/*
 * The handler of a SIGSEGV may repair the memory and go back to the
 * instruction, which then begins again. So where it changes what it has read, or
 * may have, look at all of the memory first.
 */
static void can_store(struct emulation *e, u32 to, u32 n)
{
	unsigned long left = 0;

	if (n)
		left = fault_in_safe_writeable((const char __user *)to, n);
	if (left)
		bad_address(e, to + n - left);
}

static void can_fetch(struct emulation *e, u32 from, u32 n)
{
	unsigned long left = 0;

	if (n)
		left = fault_in_readable((const char __user *)from, n);
	if (left)
		bad_address(e, from + n - left);
}

static void store(struct emulation *e, u32 to, const void *from, u32 n)
{
	unsigned long left;

	if (cannot_go_on(e))
		return;
	left = copy_to_user((void __user *)to, from, n);
	if (left)
		bad_address(e, to + n - left);
}

static void store_byte(struct emulation *e, u32 to, u8 byte)
{
	store(e, to, &byte, 1);
}

static u32 sign_and_zero(u32 v)
{
	return ((s32)v < 0 ? PSL_N : 0) | (v ? 0 : PSL_Z);
}

/* ---- strings of characters ---- */

/*
 * The operands come from the program's stack. The processor puts lengths there
 * as longwords with zeros above; a program that does it itself, whatever.
 */
#define LENGTH(operand)	((u16)(operand))
#define PIECE		64

static u32 compare_lengths(u32 n, u32 m)
{
	return ((s16)n < (s16)m ? PSL_N : 0) | (n == m ? PSL_Z : 0) |
	       (n < m ? PSL_C : 0);
}

/* MOVTC: move through a table, and fill the rest */
static void move_translated(struct emulation *e, const u32 *op)
{
	u32 n = LENGTH(op[0]), from = op[1], m = LENGTH(op[4]), to = op[5];
	u32 both = min(n, m), at, piece;
	u8 table[256], buf[PIECE];

	if (both)
		fetch(e, table, op[3], sizeof(table));
	can_fetch(e, from, both);
	can_store(e, to, m);
	for (at = 0; at < both && !e->signal; at += piece) {
		/* The strings may overlap: begin at the end that is safe. */
		u32 where = at;

		piece = min(both - at, PIECE);
		if (from < to)
			where = both - at - piece;
		fetch(e, buf, from + where, piece);
		for (u32 i = 0; i < piece; i++)
			buf[i] = table[buf[i]];
		store(e, to + where, buf, piece);
	}
	memset(buf, op[2], sizeof(buf));
	for (at = both; at < m && !e->signal; at += piece) {
		piece = min(m - at, PIECE);
		store(e, to + at, buf, piece);
	}
	e->r[0] = n - both;
	e->r[1] = from + both;
	e->r[2] = 0;
	e->r[3] = op[3];
	e->r[4] = 0;
	e->r[5] = to + m;
	e->cc = compare_lengths(n, m);
}

/* MOVTUC: move through a table until something becomes the escape character */
static void move_translated_until(struct emulation *e, const u32 *op)
{
	u32 n = LENGTH(op[0]), from = op[1], m = LENGTH(op[4]), to = op[5];
	u32 both = min(n, m), at = 0;
	bool escaped = false;
	u8 table[256], buf[PIECE];

	if (both)
		fetch(e, table, op[3], sizeof(table));
	while (at < both && !escaped && !e->signal) {
		u32 piece = min(both - at, PIECE), i;

		fetch(e, buf, from + at, piece);
		for (i = 0; i < piece; i++) {
			buf[i] = table[buf[i]];
			if (buf[i] == (u8)op[2]) {
				escaped = true;
				break;
			}
		}
		store(e, to + at, buf, i);
		at += i;
	}
	e->r[0] = n - at;
	e->r[1] = from + at;
	e->r[2] = 0;
	e->r[3] = op[3];
	e->r[4] = m - at;
	e->r[5] = to + at;
	e->cc = compare_lengths(n, m) | (escaped ? PSL_V : 0);
}

/* MATCHC: find one string in another */
static void match(struct emulation *e, const u32 *op)
{
	u32 n = LENGTH(op[0]), object = op[1], m = LENGTH(op[2]), string = op[3];
	bool found = !n;
	u32 at = 0;
	u8 first;

	if (n <= m && n) {
		first = fetch_byte(e, object);
		for (; at + n <= m && !found && !e->signal; at++) {
			u8 a[PIECE], b[PIECE];
			u32 same, piece;

			if (fetch_byte(e, string + at) != first)
				continue;
			for (same = 0; same < n && !e->signal; same += piece) {
				piece = min(n - same, PIECE);
				fetch(e, a, object + same, piece);
				fetch(e, b, string + at + same, piece);
				if (memcmp(a, b, piece))
					break;
			}
			found = same >= n;
		}
		if (found)
			at--;
	}
	e->r[0] = found ? 0 : n;
	e->r[1] = object + (found ? n : 0);
	e->r[2] = found ? m - at - n : 0;
	e->r[3] = string + (found ? at + n : m);
	e->cc = found ? PSL_Z : 0;
}

static void crc(struct emulation *e, const u32 *op)
{
	u32 sum = op[1], n = LENGTH(op[2]), from = op[3], piece;
	u32 table[16];
	u8 buf[PIECE];

	if (n)
		fetch(e, table, op[0], sizeof(table));
	for (; n && !e->signal; n -= piece, from += piece) {
		piece = min(n, PIECE);
		fetch(e, buf, from, piece);
		for (u32 i = 0; i < piece; i++) {
			sum ^= buf[i];
			sum = sum >> 4 ^ table[sum & 15];
			sum = sum >> 4 ^ table[sum & 15];
		}
	}
	e->r[0] = sum;
	e->r[1] = 0;
	e->r[2] = 0;
	e->r[3] = from;
	e->cc = sign_and_zero(sum);
}

/* ---- packed decimal ---- */

/*
 * A string of n digits takes n / 2 + 1 bytes, with two digits in each, the
 * higher first. The last has the lowest digit and the sign.
 */
#define DIGITS		31
#define PACKED_BYTES	(DIGITS / 2 + 1)

/* The lowest digit first, and room for a carry */
struct decimal {
	bool minus;
	u8 digit[DIGITS + 1];
};

static bool is_zero(const struct decimal *d)
{
	return !memchr_inv(d->digit, 0, sizeof(d->digit));
}

static bool is_minus(u8 last)
{
	return (last & 15) == 11 || (last & 15) == 13;
}

static bool good_length(struct emulation *e, u32 n)
{
	if (n > DIGITS)
		reserved_operand(e);
	return n <= DIGITS;
}

static void get_packed(struct emulation *e, struct decimal *d, u32 n, u32 from)
{
	u8 buf[PACKED_BYTES] = { };

	memset(d, 0, sizeof(*d));
	if (!good_length(e, n))
		return;
	fetch(e, buf, from, n / 2 + 1);
	for (u32 i = 0; i < n; i++) {
		u8 b = buf[n / 2 - (i + 1) / 2];

		d->digit[i] = min(i % 2 ? b & 15 : b >> 4, 9);
	}
	d->minus = is_minus(buf[n / 2]) && !is_zero(d);
}

/* Cut a result to n digits, and set the condition codes for it. */
static void fit(struct emulation *e, struct decimal *d, u32 n, bool lost)
{
	bool zero;

	for (u32 i = n; i < ARRAY_SIZE(d->digit); i++) {
		lost |= d->digit[i];
		d->digit[i] = 0;
	}
	zero = is_zero(d);
	/* Of a number that was too long, there may be "minus zero" left. */
	if (zero && !lost)
		d->minus = false;
	e->cc = (zero ? PSL_Z : d->minus ? PSL_N : 0) | (lost ? PSL_V : 0);
}

static void put_packed(struct emulation *e, struct decimal *d, u32 n, u32 to, bool lost)
{
	u8 buf[PACKED_BYTES] = { };

	if (!good_length(e, n))
		return;
	fit(e, d, n, lost);
	buf[n / 2] = d->minus ? 13 : 12;
	for (u32 i = 0; i < n; i++)
		buf[n / 2 - (i + 1) / 2] |= i % 2 ? d->digit[i] : d->digit[i] << 4;
	/* This is often one of the operands. */
	if (offset_in_page(to) + n / 2 >= PAGE_SIZE)
		can_store(e, to, n / 2 + 1);
	store(e, to, buf, n / 2 + 1);
}

static int compare_digits(const struct decimal *a, const struct decimal *b)
{
	for (int i = DIGITS; i >= 0; i--)
		if (a->digit[i] != b->digit[i])
			return a->digit[i] < b->digit[i] ? -1 : 1;
	return 0;
}

static void add_digits(struct decimal *sum, const struct decimal *a, const struct decimal *b)
{
	u8 carry = 0;

	for (int i = 0; i <= DIGITS; i++) {
		u8 x = a->digit[i] + b->digit[i] + carry;

		carry = x > 9;
		sum->digit[i] = carry ? x - 10 : x;
	}
}

/* b must not be larger than a */
static void subtract_digits(struct decimal *rest, const struct decimal *a, const struct decimal *b)
{
	u8 borrow = 0;

	for (int i = 0; i <= DIGITS; i++) {
		int x = a->digit[i] - b->digit[i] - borrow;

		borrow = x < 0;
		rest->digit[i] = borrow ? x + 10 : x;
	}
}

/* The registers afterwards: addresses of the strings, with 0 before each */
static void leave(struct emulation *e, u32 first, u32 second)
{
	e->r[0] = 0;
	e->r[1] = first;
	e->r[2] = 0;
	e->r[3] = second;
}

static void leave_third(struct emulation *e, u32 third)
{
	e->r[4] = 0;
	e->r[5] = third;
}

static void move_packed(struct emulation *e, const u32 *op)
{
	u32 carry = e->cc & PSL_C;
	struct decimal d;

	get_packed(e, &d, op[0], op[1]);
	put_packed(e, &d, op[0], op[2], false);
	e->cc |= carry;
	leave(e, op[1], op[2]);
}

static void compare_packed(struct emulation *e, u32 n, u32 first, u32 m, u32 second)
{
	struct decimal a, b;
	int order;

	get_packed(e, &a, n, first);
	get_packed(e, &b, m, second);
	if (a.minus != b.minus)
		order = a.minus ? -1 : 1;
	else
		order = a.minus ? compare_digits(&b, &a) : compare_digits(&a, &b);
	e->cc = order < 0 ? PSL_N : order ? 0 : PSL_Z;
	leave(e, first, second);
}

/* ADDP and SUBP: the second and the first, whose sign changes to subtract */
static void add_packed(struct emulation *e, const u32 *op, bool subtract, u32 n, u32 to)
{
	struct decimal a, b, sum;

	get_packed(e, &a, op[0], op[1]);
	get_packed(e, &b, op[2], op[3]);
	a.minus ^= subtract;
	if (a.minus == b.minus) {
		add_digits(&sum, &a, &b);
		sum.minus = a.minus;
	} else if (compare_digits(&a, &b) < 0) {
		subtract_digits(&sum, &b, &a);
		sum.minus = b.minus;
	} else {
		subtract_digits(&sum, &a, &b);
		sum.minus = a.minus;
	}
	put_packed(e, &sum, n, to, false);
	leave(e, op[1], op[3]);
}

static void multiply_packed(struct emulation *e, const u32 *op)
{
	struct decimal a, b, product;
	u16 sum[2 * (DIGITS + 1)] = { };
	bool lost = false;
	u32 carry = 0;

	get_packed(e, &a, op[0], op[1]);
	get_packed(e, &b, op[2], op[3]);
	for (int i = 0; i < DIGITS; i++)
		for (int j = 0; a.digit[i] && j < DIGITS; j++)
			sum[i + j] += a.digit[i] * b.digit[j];
	for (int i = 0; i < ARRAY_SIZE(sum); i++) {
		u32 x = sum[i] + carry;

		carry = x / 10;
		x -= carry * 10;
		if (i <= DIGITS)
			product.digit[i] = x;
		else
			lost |= x;
	}
	product.minus = a.minus != b.minus;
	put_packed(e, &product, op[4], op[5], lost);
	leave(e, op[1], op[3]);
	leave_third(e, op[5]);
}

/* DIVP: the second by the first */
static void divide_packed(struct emulation *e, const u32 *op)
{
	struct decimal by, a, rest = { }, quotient = { };

	get_packed(e, &by, op[0], op[1]);
	get_packed(e, &a, op[2], op[3]);
	if (!good_length(e, op[4]))
		return;
	if (is_zero(&by)) {
		fail(e, SIGFPE, FPE_INTDIV, 0);
		return;
	}
	for (int i = DIGITS; i >= 0; i--) {
		memmove(rest.digit + 1, rest.digit, DIGITS);
		rest.digit[0] = a.digit[i];
		while (compare_digits(&rest, &by) >= 0) {
			subtract_digits(&rest, &rest, &by);
			quotient.digit[i]++;
		}
	}
	quotient.minus = a.minus != by.minus;
	put_packed(e, &quotient, op[4], op[5], false);
	leave(e, op[1], op[3]);
	leave_third(e, op[5]);
}

/*
 * ASHP: shift by a number of digits, to the left if it is positive. To the
 * right, something is added to the last digit that goes, for rounding.
 */
static void shift_packed(struct emulation *e, const u32 *op)
{
	int by = (s8)op[0];
	struct decimal a, d = { };
	bool lost = false;

	get_packed(e, &a, op[1], op[2]);
	for (int i = 0; i <= DIGITS; i++) {
		if (i + by >= 0 && i + by <= DIGITS)
			d.digit[i + by] = a.digit[i];
		else if (by > 0)
			lost |= a.digit[i];
	}
	if (by < 0 && -by - 1 <= DIGITS && a.digit[-by - 1] + (op[3] & 15) > 9) {
		struct decimal one = { .digit = { 1 } };

		add_digits(&d, &d, &one);
	}
	d.minus = a.minus;
	put_packed(e, &d, op[4], op[5], lost);
	leave(e, op[2], op[5]);
}

static void long_to_packed(struct emulation *e, const u32 *op)
{
	struct decimal d = { .minus = (s32)op[0] < 0 };
	u32 v = d.minus ? -op[0] : op[0];

	for (int i = 0; v; i++, v /= 10)
		d.digit[i] = v % 10;
	put_packed(e, &d, op[1], op[2], false);
	leave(e, 0, op[2]);
}

static void packed_to_long(struct emulation *e, const u32 *op)
{
	struct decimal d;
	bool over = false;
	u32 v = 0;

	get_packed(e, &d, op[0], op[1]);
	for (int i = DIGITS; i >= 0; i--) {
		over |= v > U32_MAX / 10 || v * 10 > U32_MAX - d.digit[i];
		v = v * 10 + d.digit[i];
	}
	over |= v > (d.minus ? 0x80000000 : 0x7fffffff);
	if (d.minus)
		v = -v;
	/* A register is given as the complement of its number, and comes last. */
	if (~op[2] > 14)
		store(e, op[2], &v, sizeof(v));
	leave(e, op[1], 0);
	if (~op[2] <= 14)
		e->r[~op[2]] = v;
	e->cc = sign_and_zero(v) | (over ? PSL_V : 0);
	if (over && e->traps & PSL_IV)
		fail(e, SIGFPE, FPE_INTOVF, 0);
}

/* "Leading separate" strings have a sign in front of the digits. */
static void separate_to_packed(struct emulation *e, const u32 *op)
{
	u32 n = op[0];
	u8 buf[DIGITS + 1];
	struct decimal d = { };

	if (!good_length(e, n))
		return;
	fetch(e, buf, op[1], n + 1);
	if (buf[0] != '+' && buf[0] != '-' && buf[0] != ' ')
		reserved_operand(e);
	for (u32 i = 0; i < n; i++) {
		d.digit[i] = buf[n - i] - '0';
		if (d.digit[i] > 9)
			reserved_operand(e);
	}
	d.minus = buf[0] == '-' && !is_zero(&d);
	put_packed(e, &d, op[2], op[3], false);
	leave(e, op[1], op[3]);
}

static void packed_to_separate(struct emulation *e, const u32 *op)
{
	u32 n = op[2];
	u8 buf[DIGITS + 1];
	struct decimal d;

	get_packed(e, &d, op[0], op[1]);
	if (!good_length(e, n))
		return;
	buf[0] = d.minus ? '-' : '+';
	for (u32 i = 0; i < n; i++)
		buf[n - i] = '0' + d.digit[i];
	store(e, op[3], buf, n + 1);
	fit(e, &d, n, false);
	leave(e, op[1], op[3]);
}

/* "Trailing" strings have it in the last digit, as a table says. */
static void trailing_to_packed(struct emulation *e, const u32 *op)
{
	u32 n = op[0];
	u8 buf[DIGITS], last;
	struct decimal d = { };

	if (!good_length(e, n))
		return;
	fetch(e, buf, op[1], n);
	if (n) {
		last = fetch_byte(e, op[2] + buf[n - 1]);
		d.digit[0] = last >> 4;
		if (d.digit[0] > 9 || (last & 15) < 10)
			reserved_operand(e);
		d.minus = is_minus(last);
	}
	for (u32 i = 1; i < n; i++) {
		d.digit[i] = buf[n - 1 - i] - '0';
		if (d.digit[i] > 9)
			reserved_operand(e);
	}
	d.minus &= !is_zero(&d);
	put_packed(e, &d, op[3], op[4], false);
	leave(e, op[1], op[4]);
}

static void packed_to_trailing(struct emulation *e, const u32 *op)
{
	u32 n = op[3];
	u8 buf[DIGITS];
	struct decimal d;

	get_packed(e, &d, op[0], op[1]);
	if (!good_length(e, n))
		return;
	if (n) {
		buf[n - 1] = fetch_byte(e, op[2] + fetch_byte(e, op[1] + op[0] / 2));
		for (u32 i = 1; i < n; i++)
			buf[n - 1 - i] = '0' + d.digit[i];
		store(e, op[4], buf, n);
	}
	fit(e, &d, n, false);
	leave(e, op[1], op[4]);
}

/* ---- EDITPC: a packed decimal number as text, by a pattern ---- */

struct edit {
	struct emulation *e;
	u8 digits[PACKED_BYTES];
	u32 total;		/* digits in the number, */
	u32 left;		/* how many of them are to come, */
	u32 zeros;		/* and as many zeros before them */
	u32 to;
	u8 fill, sign;
};

static u8 next_digit(struct edit *d)
{
	u8 b;

	if (d->zeros) {
		d->zeros--;
		return 0;
	}
	if (!d->left) {
		reserved_operand(d->e);
		return 0;
	}
	b = d->digits[d->total / 2 - d->left / 2];
	return d->left-- % 2 ? b >> 4 : b & 15;
}

static void put_char(struct edit *d, u8 c)
{
	store_byte(d->e, d->to++, c);
}

static void put_digits(struct edit *d, u32 n, bool floating_sign)
{
	struct emulation *e = d->e;

	while (n-- && !e->signal) {
		u8 digit = next_digit(d);

		if (digit) {
			if (floating_sign && !(e->cc & PSL_C))
				put_char(d, d->sign);
			e->cc = (e->cc | PSL_C) & ~PSL_Z;
		}
		put_char(d, e->cc & PSL_C ? '0' + digit : d->fill);
	}
}

/* Pattern operators with a character or a count */
static void edit_with(struct edit *d, u8 operator, u8 c)
{
	struct emulation *e = d->e;

	switch (operator) {
	case 0x40:					/* EO$LOAD_FILL */
		d->fill = c;
		break;
	case 0x41:					/* EO$LOAD_SIGN */
		d->sign = c;
		break;
	case 0x42:					/* EO$LOAD_PLUS */
		if (!(e->cc & PSL_N))
			d->sign = c;
		break;
	case 0x43:					/* EO$LOAD_MINUS */
		if (e->cc & PSL_N)
			d->sign = c;
		break;
	case 0x44:					/* EO$INSERT */
		put_char(d, e->cc & PSL_C ? c : d->fill);
		break;
	case 0x45:					/* EO$BLANK_ZERO */
	case 0x46:					/* EO$REPLACE_SIGN */
		if (!c)
			reserved_operand(e);
		if (!(e->cc & PSL_Z))
			break;
		for (u32 i = c; i; i--) {
			store_byte(e, d->to - i, d->fill);
			if (operator == 0x46)
				break;
		}
		break;
	case 0x47:					/* EO$ADJUST_INPUT */
		if (!c || c > DIGITS) {
			reserved_operand(e);
			break;
		}
		d->zeros = 0;
		if (d->left < c)
			d->zeros = c - d->left;
		while (d->left > c)
			if (next_digit(d))
				e->cc = (e->cc | PSL_V | PSL_C) & ~PSL_Z;
		break;
	default:
		reserved_operand(e);
	}
}

static void edit(struct emulation *e, const u32 *op)
{
	struct edit d = { .e = e, .total = op[0], .left = op[0], .to = op[3],
			  .fill = ' ', .sign = ' ' };
	u32 pattern = op[2];
	u8 operator;

	if (!good_length(e, op[0]))
		return;
	fetch(e, d.digits, op[1], op[0] / 2 + 1);
	e->cc = PSL_Z;
	if (is_minus(d.digits[op[0] / 2])) {
		e->cc |= PSL_N;
		d.sign = '-';
	}
	while ((operator = fetch_byte(e, pattern))) {
		pattern++;
		switch (operator) {
		case 0x01:				/* EO$END_FLOAT */
			if (!(e->cc & PSL_C))
				put_char(&d, d.sign);
			e->cc |= PSL_C;
			break;
		case 0x02:				/* EO$CLEAR_SIGNIF */
			e->cc &= ~PSL_C;
			break;
		case 0x03:				/* EO$SET_SIGNIF */
			e->cc |= PSL_C;
			break;
		case 0x04:				/* EO$STORE_SIGN */
			put_char(&d, d.sign);
			break;
		case 0x40 ... 0x47:
			edit_with(&d, operator, fetch_byte(e, pattern++));
			break;
		case 0x81 ... 0x8f:			/* EO$FILL */
			for (int i = operator & 15; i; i--)
				put_char(&d, d.fill);
			break;
		case 0x91 ... 0x9f:			/* EO$MOVE */
			put_digits(&d, operator & 15, false);
			break;
		case 0xa1 ... 0xaf:			/* EO$FLOAT */
			put_digits(&d, operator & 15, true);
			break;
		default:
			reserved_operand(e);
		}
		if (e->signal)
			return;
	}
	if (d.left || d.zeros)
		reserved_operand(e);
	if (e->cc & PSL_Z)
		e->cc &= ~PSL_N;
	e->r[0] = op[0];
	e->r[1] = op[1];
	e->r[2] = 0;
	e->r[3] = pattern;
	e->r[4] = 0;
	e->r[5] = d.to;
}

/* ---- all together ---- */

static void execute(struct emulation *e, u32 opcode, const u32 *op)
{
	switch (opcode) {
	case 0x08:	/* CVTPS */
		packed_to_separate(e, op);
		break;
	case 0x09:	/* CVTSP */
		separate_to_packed(e, op);
		break;
	case 0x0b:	/* CRC */
		crc(e, op);
		return;
	case 0x20:	/* ADDP4 */
	case 0x22:	/* SUBP4 */
		add_packed(e, op, opcode & 2, op[2], op[3]);
		break;
	case 0x21:	/* ADDP6 */
	case 0x23:	/* SUBP6 */
		add_packed(e, op, opcode & 2, op[4], op[5]);
		leave_third(e, op[5]);
		break;
	case 0x24:	/* CVTPT */
		packed_to_trailing(e, op);
		break;
	case 0x25:	/* MULP */
		multiply_packed(e, op);
		break;
	case 0x26:	/* CVTTP */
		trailing_to_packed(e, op);
		break;
	case 0x27:	/* DIVP */
		divide_packed(e, op);
		break;
	case 0x2e:	/* MOVTC */
		move_translated(e, op);
		return;
	case 0x2f:	/* MOVTUC */
		move_translated_until(e, op);
		return;
	case 0x34:	/* MOVP */
		move_packed(e, op);
		break;
	case 0x35:	/* CMPP3 */
		compare_packed(e, op[0], op[1], op[0], op[2]);
		return;
	case 0x36:	/* CVTPL */
		packed_to_long(e, op);
		return;
	case 0x37:	/* CMPP4 */
		compare_packed(e, op[0], op[1], op[2], op[3]);
		return;
	case 0x38:	/* EDITPC */
		edit(e, op);
		break;
	case 0x39:	/* MATCHC */
		match(e, op);
		return;
	case 0xf8:	/* ASHP */
		shift_packed(e, op);
		break;
	case 0xf9:	/* CVTLP */
		long_to_packed(e, op);
		break;
	default:
		fail(e, SIGILL, ILL_ILLOPC, 0);
		return;
	}
	/* This is a trap: the result has been stored. */
	if (e->cc & PSL_V && e->traps & PSL_DV)
		fail(e, SIGFPE, FPE_INTOVF, 0);
}

/* Called for CHMK from the user page. */
void emulate_instruction(struct pt_regs *regs)
{
	struct emulation e = { };
	struct frame f;
	u32 r[15];

	if (copy_from_user(&f, (void __user *)regs->sp, sizeof(f))) {
		force_sig(SIGSEGV);
		return;
	}
	BUILD_BUG_ON(offsetof(struct pt_regs, r) || offsetof(struct pt_regs, sp) != 14 * 4);
	memcpy(r, regs, sizeof(r));
	r[14] += sizeof(f);

	e.r = r;
	e.cc = f.psl & (PSL_N | PSL_Z | PSL_V | PSL_C);
	e.traps = f.psl & (PSL_DV | PSL_IV);
	execute(&e, f.opcode, f.operand);

	regs->sp += sizeof(f);
	regs->psl = (regs->psl & ~0xff) | (f.psl & 0xf0) | e.cc;
	if (f.psl & PSL_T)
		regs->psl |= PSL_TP;		/* for the instruction just done */
	regs->pc = f.next_pc;
	if (!e.signal || e.signal == SIGFPE)
		memcpy(regs, r, sizeof(r));
	else
		regs->pc = f.pc;
	if (e.signal && !fatal_signal_pending(current))
		force_sig_fault(e.signal, e.code,
				(void __user *)(e.signal == SIGSEGV ? e.address : regs->pc));
}
