/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 lbe-142x contributors
 */
#ifndef LBE_ERROR_H
#define LBE_ERROR_H

/* Every fallible function returns LBE_OK or one of these negative codes and
 * records a message with lbe_fail(). Only main.c prints, so text and JSON
 * output report the same error. */
enum lbe_err {
	LBE_OK            = 0,
	LBE_E_IO          = -1,  /* USB / serial transfer failed */
	LBE_E_NOT_FOUND   = -2,  /* no matching device */
	LBE_E_ACCESS      = -3,  /* device present, no permission */
	LBE_E_AMBIGUOUS   = -4,  /* several devices match the selection */
	LBE_E_UNSUPPORTED = -5,  /* this model has no such feature */
	LBE_E_PARAM       = -6,  /* invalid value, option or settings file */
	LBE_E_TIMEOUT     = -7,  /* the device did not answer in time */
	LBE_E_VERIFY      = -8,  /* read-back differs from what was sent */
	LBE_E_FILE        = -9   /* cannot read or write a file */
};

/* Process exit codes. */
#define LBE_EXIT_OK         0
#define LBE_EXIT_DEVICE     1  /* not found, no access, I/O, timeout, file */
#define LBE_EXIT_USAGE      2  /* invalid option, value or settings file */
#define LBE_EXIT_NOT_LOCKED 3  /* --check: no GPS or PLL lock */
#define LBE_EXIT_VERIFY     4  /* the device reports other settings */

#if defined(__GNUC__) && !defined(__MINGW32__)
#define LBE_PRINTF(a, b) __attribute__((format(printf, a, b)))
#else
#define LBE_PRINTF(a, b)
#endif

/* Record a message and return `code`. */
int lbe_fail(int code, const char *fmt, ...) LBE_PRINTF(2, 3);

const char *lbe_error_text(void);           /* last recorded message */
const char *lbe_error_name(int code);       /* "not_found", "io", ... */
int         lbe_error_exit_code(int code);  /* LBE_EXIT_* */

#endif
