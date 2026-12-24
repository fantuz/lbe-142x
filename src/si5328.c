/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2024-2026 Benjamin Vernoux
 */
#include "si5328.h"

#include <stddef.h>

#define LS_MAX (1ULL << 20)
#define N3_MAX (1ULL << 19)

static uint64_t gcd64(uint64_t a, uint64_t b) {
	while (b) { uint64_t t = b; b = a % b; a = t; }
	return a;
}

/* Split `n` into a high speed divider 4..11 (largest first) and a low speed
 * divider that is even, or 1 where `one_ok`. */
static int split_divider(uint64_t n, int one_ok, uint32_t *hs, uint32_t *ls) {
	for (uint32_t h = 11; h >= 4; h--) {
		if (n % h) continue;
		uint64_t l = n / h;
		if (l == 1 ? !one_ok : (l < 2 || l > LS_MAX || (l & 1))) continue;
		*hs = h;
		*ls = (uint32_t)l;
		return 0;
	}
	return -1;
}

/* Feedback divider m and output divider d into a plan. */
static int set_dividers(struct si5328_plan *p, uint64_t m, uint64_t d) {
	return split_divider(m, 0, &p->n2_hs, &p->n2_ls) < 0 ||
	       split_divider(d, 1, &p->n1_hs, &p->nc1_ls) < 0 ? -1 : 0;
}

/* Factory reference, N3 = 1, oscillator at 5.0 to 6.5 GHz. This goes above
 * the 5.67 GHz of the chip's manual on purpose: 10 MHz lands on 6.1 GHz,
 * which is also what Leo Bodnar's own firmware uses, and it is what v1.2 of
 * this tool was tested with on a real Mini. */
static int solve_factory(uint32_t f_out, struct si5328_plan *plan) {
	uint64_t g = gcd64(f_out, SI5328_FIN_DEFAULT);
	uint64_t p = f_out / g, q = SI5328_FIN_DEFAULT / g;

	plan->fin = SI5328_FIN_DEFAULT;
	plan->n3  = 1;
	for (uint64_t k = 1; k <= 4096; k++) {
		uint64_t fosc = SI5328_FIN_DEFAULT * k * p;
		if (fosc < 5000000000ULL) continue;
		if (fosc > 6500000000ULL) break;
		if (set_dividers(plan, k * p, k * q) == 0) return 0;
	}
	return -1;
}

/* Output f_out / f3 = w (a whole number): N3 is as small as the ratio allows. */
static int solve_ratio(uint32_t f_out, uint64_t w, struct si5328_plan *plan) {
	uint64_t v   = gcd64(f_out, w);
	uint64_t n3  = w / v;
	uint64_t fin = f_out / v;
	if (fin > SI5328_FIN_MAX || n3 > N3_MAX) return -1;
	if (f_out < w * SI5328_F3_MIN || f_out > w * SI5328_F3_MAX) return -1;

	plan->fin = (uint32_t)fin;
	plan->n3  = (uint32_t)n3;
	uint64_t last = SI5328_FOSC_MAX / f_out;
	for (uint64_t d = (SI5328_FOSC_MIN + f_out - 1) / f_out; d <= last; d++)
		if (set_dividers(plan, d * w, d) == 0) return 0;
	return -1;
}

/* f3 = fin = u * f_out, for outputs below the reference. */
static int solve_multiple(uint32_t f_out, uint64_t u, struct si5328_plan *plan) {
	uint64_t fin = u * f_out;
	if (fin < SI5328_F3_MIN || fin > SI5328_F3_MAX) return -1;

	plan->fin = (uint32_t)fin;
	plan->n3  = 1;
	uint64_t last = SI5328_FOSC_MAX / fin;
	for (uint64_t m = (SI5328_FOSC_MIN + fin - 1) / fin; m <= last; m++)
		if (set_dividers(plan, m, m * u) == 0) return 0;
	return -1;
}

/* Other references, oscillator inside the range of the manual. The search
 * starts at the factory phase detector frequency and moves away from it,
 * because the loop bandwidth code sent with the plan was chosen for that. */
static int solve_other(uint32_t f_out, struct si5328_plan *plan) {
	int above = f_out >= SI5328_FIN_DEFAULT;
	uint64_t centre = above
		? (f_out + SI5328_FIN_DEFAULT / 2) / SI5328_FIN_DEFAULT
		: (SI5328_FIN_DEFAULT + f_out / 2) / f_out;
	uint64_t limit = above ? f_out / SI5328_F3_MIN : SI5328_F3_MAX / f_out;

	for (uint64_t off = 0; off <= limit; off++) {
		uint64_t c[2] = { centre + off, centre > off ? centre - off : 0 };
		for (int i = 0; i < (off ? 2 : 1); i++) {
			if (!c[i]) continue;
			if ((above ? solve_ratio(f_out, c[i], plan)
			           : solve_multiple(f_out, c[i], plan)) == 0)
				return 0;
		}
	}
	return -1;
}

int si5328_solve(uint32_t f_out, struct si5328_plan *p) {
	if (f_out == 0) return -1;
	if (solve_factory(f_out, p) == 0) return 0;
	return solve_other(f_out, p);
}

uint32_t si5328_nearest(uint32_t f_out, uint32_t span) {
	struct si5328_plan p;
	for (uint32_t off = 0; off <= span; off++) {
		if (f_out > off && si5328_solve(f_out - off, &p) == 0) return f_out - off;
		if (f_out <= UINT32_MAX - off && si5328_solve(f_out + off, &p) == 0)
			return f_out + off;
	}
	return 0;
}

uint32_t si5328_fout(const struct si5328_plan *p, int *exact) {
	uint64_t num = (uint64_t)p->fin * p->n2_hs * p->n2_ls;
	uint64_t den = (uint64_t)p->n3 * p->n1_hs * p->nc1_ls;
	if (exact) *exact = den != 0 && num % den == 0;
	return den ? (uint32_t)(num / den) : 0;
}

uint64_t si5328_fosc(const struct si5328_plan *p) {
	return p->n3 ? (uint64_t)p->fin * p->n2_hs * p->n2_ls / p->n3 : 0;
}
