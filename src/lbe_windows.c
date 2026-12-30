/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 lbe-142x contributors
 */
#include "lbe_windows.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static int same_start(const char *text, const char *start) {
	for (; *start; text++, start++)
		if (toupper((unsigned char)*text) != toupper((unsigned char)*start)) return 0;
	return 1;
}

enum lbe_port_match lbe_windows_match_id(const char *id, uint16_t vid,
                                         uint16_t pid, const char *serial) {
	char start[32];
	snprintf(start, sizeof start, "USB\\VID_%04X&PID_%04X", vid, pid);
	if (!same_start(id, start)) return LBE_PORT_OTHER;
	const char *after = id + strlen(start);
	if (*after != '\\' && *after != '&') return LBE_PORT_OTHER;
	const char *last = strrchr(id, '\\') + 1;
	if (strchr(last, '&') || !serial || !serial[0]) return LBE_PORT_LIKELY;
	return strlen(last) == strlen(serial) && same_start(last, serial)
		? LBE_PORT_SURE : LBE_PORT_OTHER;
}
