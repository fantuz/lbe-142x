/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 lbe-142x contributors
 */
#include "lbe_error.h"

#include <stdarg.h>
#include <stdio.h>

static char last_error[768];

int lbe_fail(int code, const char *fmt, ...) {
	/* Format into a scratch buffer: an argument may be the previous
	 * message, when a caller adds context to it. */
	char buf[sizeof last_error];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	snprintf(last_error, sizeof last_error, "%s", buf);
	return code;
}

const char *lbe_error_text(void) {
	return last_error[0] ? last_error : "unknown error";
}

const char *lbe_error_name(int code) {
	switch (code) {
	case LBE_OK:            return "ok";
	case LBE_E_IO:          return "io";
	case LBE_E_NOT_FOUND:   return "not_found";
	case LBE_E_ACCESS:      return "access";
	case LBE_E_AMBIGUOUS:   return "ambiguous";
	case LBE_E_UNSUPPORTED: return "unsupported";
	case LBE_E_PARAM:       return "parameter";
	case LBE_E_TIMEOUT:     return "timeout";
	case LBE_E_VERIFY:      return "verify";
	case LBE_E_FILE:        return "file";
	default:                return "error";
	}
}

int lbe_error_exit_code(int code) {
	switch (code) {
	case LBE_OK:            return LBE_EXIT_OK;
	case LBE_E_AMBIGUOUS:
	case LBE_E_UNSUPPORTED:
	case LBE_E_PARAM:       return LBE_EXIT_USAGE;
	case LBE_E_VERIFY:      return LBE_EXIT_VERIFY;
	default:                return LBE_EXIT_DEVICE;
	}
}
