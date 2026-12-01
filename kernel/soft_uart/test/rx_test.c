/*
 * Desktop test of the RX decoder (soft_uart_rx.h): sends random characters back to back, as
 * the display does, turns them into edge times with simulated interrupt latency, and checks
 * every character comes out right.
 *
 *   cc -O2 -o rx_test rx_test.c && ./rx_test
 */
#include <stdio.h>
#include <stdlib.h>
#include "../soft_uart_rx.h"

static unsigned long long seed = 12345;
static double rnd(void)   /* 0..1 */
{
	seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
	return (double)(seed >> 11) / (double)(1ULL << 53);
}

/* Latency of the GPIO interrupt: usually a few us, sometimes much more. */
static long long latency(double typical_us, double worst_us, double p_worst)
{
	double us = rnd() < p_worst ? rnd() * worst_us : rnd() * typical_us;
	return (long long)(us * 1000);
}

struct edge { long long t; int level; };

/*
 * Run one trial: messages of msg_len characters back to back, with gap_bits idle bits after
 * each message.
 * clock_err: the sender's baud error (0.02 = 2% fast). Returns the number of wrong characters.
 */
static int trial(int baud, int n, int msg_len, int gap_bits, double clock_err, double typ_us, double worst_us,
		 double p_worst, int verbose)
{
	const long long bit = 1000000000LL / baud;
	const double sbit = 1e9 / (baud * (1 + clock_err));
	unsigned char *sent = malloc(n);
	double *start = malloc(sizeof(double) * n);   /* when each character's start bit was sent */
	int *ok = calloc(n, sizeof(int));
	struct edge *edges = malloc(sizeof(*edges) * n * 11);
	int ne = 0, i, b, line = 1, got = 0, bad = 0, started;
	double t = 1e6;
	struct su_rx r = {0};

	for (i = 0; i < n; i++) {
		int frame = (rnd() * 256);
		sent[i] = frame;
		start[i] = t;
		frame = (frame << 1) | 0x200;   /* start 0, 8 data bits, stop 1 */
		for (b = 0; b < 10; b++) {
			int lv = (frame >> b) & 1;
			if (lv != line) {
				edges[ne].t = (long long)(t + b * sbit);
				edges[ne].level = lv;
				ne++;
				line = lv;
			}
		}
		t += (10 + ((i + 1) % msg_len ? 0 : gap_bits)) * sbit;
	}
	/*
	 * Interrupt latency delays each edge's timestamp; the handler sees edges in order. Each
	 * decoded character is matched, by the time of its start bit, to the character sent then.
	 */
	long long last = 0;
	int j = 0;
#define CHECK(c, t0) do { \
		while (j + 1 < n && start[j + 1] - bit / 2 <= (t0)) j++; \
		if ((t0) - start[j] < bit / 2 + 120000 && (c) == sent[j]) ok[j] = 1; \
		else if (verbose) printf("  #%d sent %02x got %03x\n", j, sent[j], (c)); \
		got++; \
	} while (0)
	for (i = 0; i < ne; i++) {
		long long ts = edges[i].t + latency(typ_us, worst_us, p_worst);
		if (ts < last)
			ts = last;   /* handlers run in order */
		last = ts;
		/* the timer ends a character 9.75 bits after its start if no edge came first */
		if (r.active && ts >= r.t0 + bit * 39 / 4) {
			long long t0 = r.t0;
			int c = su_rx_finish(&r);
			CHECK(c, t0);
		}
		long long t0 = r.t0;
		int c = su_rx_edge(&r, ts, edges[i].level, bit, &started);
		if (c != SU_NONE)
			CHECK(c, t0);
	}
	if (r.active) {
		long long t0 = r.t0;
		int c = su_rx_finish(&r);
		CHECK(c, t0);
	}
	for (i = 0; i < n; i++)
		bad += !ok[i];
	(void)got;
	free(start);
	free(ok);
	free(sent);
	free(edges);
	return bad;
}

int main(void)
{
	struct { const char *name; int baud, msg, gap; double err, typ, worst, p; } cases[] = {
		{"9600, no latency",                 9600, 1000000, 0,  0.0,    0,   0,   0},
		{"9600, 0-20us latency",             9600, 1000000, 0,  0.0,   20,   0,   0},
		{"9600, 0-40us, 1% up to 50us",      9600, 1000000, 0,  0.0,   40,  50, 0.01},
		{"9600, 2% fast, 0-20us",            9600, 1000000, 0,  0.02,  20,   0,   0},
		{"9600, 2% slow, 0-20us",            9600, 1000000, 0, -0.02,  20,   0,   0},
		{"9600, 9-char messages, 0-20us",   9600,       9, 3,  0.0,   20,   0,   0},
		{"19200, 0-15us",                   19200, 1000000, 0,  0.0,   15,   0,   0},
		{"9600, 0.01% up to 150us, unbroken stream", 9600, 1000000, 0, 0.0, 20, 150, 0.0001},
		{"9600, 1% up to 100us, 9-char messages", 9600, 9, 20, 0.0, 20, 100, 0.01},
	};
	int fails = 0;

	for (unsigned k = 0; k < sizeof(cases) / sizeof(cases[0]); k++) {
		const int n = 100000;
		int bad = trial(cases[k].baud, n, cases[k].msg, cases[k].gap, cases[k].err, cases[k].typ,
				cases[k].worst, cases[k].p, 0);
		int expect_clean = k < sizeof(cases) / sizeof(cases[0]) - 2;
		printf("%-48s %6d / %d wrong%s\n", cases[k].name, bad, n,
		       expect_clean && bad ? "   FAIL" : "");
		if (expect_clean && bad)
			fails++;
	}
	return fails ? 1 : 0;
}
