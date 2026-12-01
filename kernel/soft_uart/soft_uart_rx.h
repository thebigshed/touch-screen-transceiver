/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Decoding of 8N1 serial characters from the times of the RX line's edges.
 *
 * Plain C with no kernel headers, so the same code runs in the driver (soft_uart.c) and in the
 * desktop test (test/rx_test.c), which feeds it jittered edge times.
 *
 * Every edge's time is taken in the GPIO interrupt. A character starts with a falling edge (the
 * start bit); each later edge falls on a bit boundary, so its bit index is its time since the
 * start, in bit times, rounded. Between edges the line holds its level. Trailing 1 bits have no
 * edge, so a timer ends the character after the stop bit (su_rx_finish), or the next start bit
 * does. Rounding to the nearest boundary tolerates up to half a bit of interrupt latency.
 */
#ifndef SOFT_UART_RX_H
#define SOFT_UART_RX_H

#define SU_NONE (-1)       /* no character finished */
#define SU_FRAMING 0x100   /* or'ed into a character whose stop bit was 0 */

struct su_rx {
	int active;          /* inside a character */
	long long t0;        /* time of its start edge, ns */
	int idx;             /* bit index (0 start, 1-8 data, 9 stop) where `level` began */
	int level;           /* the line's level since bit idx */
	unsigned int byte;
};

/* The data bits from r->idx up to (not including) bit `upto` had r->level. */
static inline void su_rx_fill(struct su_rx *r, int upto)
{
	int i;

	if (upto > 10)
		upto = 10;
	for (i = r->idx; i < upto; i++)
		if (r->level && i >= 1 && i <= 8)
			r->byte |= 1u << (i - 1);
	if (upto > r->idx)
		r->idx = upto;
}

/* End the character: the line has held r->level through the stop bit. */
static inline int su_rx_finish(struct su_rx *r)
{
	su_rx_fill(r, 10);
	r->active = 0;
	return r->level ? (int)r->byte : (int)(r->byte | SU_FRAMING);
}

/*
 * An edge at time t (ns), after which the line reads `level`. bit: one bit time (ns).
 * Returns a finished character (the previous one, if this edge is the next start bit) or
 * SU_NONE. *started is set when this edge begins a character.
 */
static inline int su_rx_edge(struct su_rx *r, long long t, int level, long long bit, int *started)
{
	int done = SU_NONE;

	*started = 0;
	if (r->active) {
		long long n = (t - r->t0 + bit / 2) / bit;   /* nearest bit boundary */

		if (n >= 10) {
			done = su_rx_finish(r);   /* this is the next character's start bit */
		} else {
			/*
			 * Latency only ever delays a timestamp. If this edge, taken back n bits,
			 * lands before the start edge, the start edge was the late one: move it,
			 * so the bits after this are measured from a truer start.
			 */
			long long t0 = t - n * bit;

			if (t0 < r->t0)
				r->t0 = t0;
			if (level == r->level)
				return SU_NONE;   /* a missed edge or a glitch: nothing to learn */
			su_rx_fill(r, (int)n);
			r->level = level;
			return SU_NONE;
		}
	}
	if (level == 0) {   /* falling edge on an idle line: a start bit */
		r->active = 1;
		r->t0 = t;
		r->idx = 0;
		r->level = 0;
		r->byte = 0;
		*started = 1;
	}
	return done;
}

#endif
