/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2024-2026 Benjamin Vernoux
 */
#ifndef SI5328_H
#define SI5328_H

#include <stdint.h>

/* Divider chain of the Si5328 in the LBE-Mini:
 *   f3    = fin / N3                      phase detector
 *   fosc  = f3 * N2_HS * N2_LS            oscillator
 *   f_out = fosc / (N1_HS * NC1_LS)
 * N1_HS, N2_HS in [4,11]; N2_LS even in [2,2^20]; NC1_LS 1 or even up to
 * 2^20; N3 in [1,2^19]. */
struct si5328_plan {
	uint32_t fin;
	uint32_t n3;
	uint32_t n2_hs, n2_ls;
	uint32_t n1_hs, nc1_ls;
};

/* Reference the factory settings use, with N3 = 1. */
#define SI5328_FIN_DEFAULT   97600u
/* The u-blox time pulse goes up to 10 MHz. */
#define SI5328_FIN_MAX       10000000u
#define SI5328_F3_MIN        10000u
#define SI5328_F3_MAX        2000000u
/* Oscillator range of the chip according to its manual. */
#define SI5328_FOSC_MIN      4850000000ULL
#define SI5328_FOSC_MAX      5670000000ULL

/* Find dividers that give exactly `f_out` Hz. Returns 0, or -1 if there is
 * no exact solution. */
int si5328_solve(uint32_t f_out, struct si5328_plan *p);

/* Closest frequency to `f_out` within `span` Hz that si5328_solve() can
 * reach, or 0. */
uint32_t si5328_nearest(uint32_t f_out, uint32_t span);

/* Output and oscillator frequency of a plan, rounded down to whole Hz.
 * *exact (if not NULL) tells whether the output is a whole number of Hz. */
uint32_t si5328_fout(const struct si5328_plan *p, int *exact);
uint64_t si5328_fosc(const struct si5328_plan *p);

#endif
