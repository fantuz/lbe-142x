/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2024-2026 Benjamin Vernoux
 */
#ifndef LBE_PLATFORM_H
#define LBE_PLATFORM_H

#include <stddef.h>
#include <stdint.h>

/* Platform-abstraction layer for OS/console primitives. All
 * #ifdef _WIN32 / __linux__ / _MSC_VER branches for these operations
 * live in src/lbe_platform.c; callers stay portable. */

void lbe_sleep_ms(int ms);

/* Monotonic millisecond counter. Wraps every ~49 days; only use for
 * short-interval deltas. */
uint32_t lbe_millis(void);

/* Copy env var `name` into `out` (NUL-terminated). Returns 1 if set
 * and non-empty, 0 otherwise. */
int  lbe_getenv(const char *name, char *out, size_t n);

/* Current UTC time as "2026-12-24T10:00:00Z". */
void lbe_utc_now(char *out, size_t n);

/* Write a file so that `path` holds either its old or the complete new
 * content. Returns LBE_OK or LBE_E_FILE. */
int  lbe_write_file(const char *path, const char *data, size_t len);

/* Enable ANSI escapes in the current console (no-op where unneeded). */
void lbe_enable_vt(void);

#endif
