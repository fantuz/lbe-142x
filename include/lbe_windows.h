/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 lbe-142x contributors
 */
#ifndef LBE_WINDOWS_H
#define LBE_WINDOWS_H

#include <stdint.h>

enum lbe_port_match {
	LBE_PORT_OTHER,   /* another device, or another clock of this model */
	LBE_PORT_LIKELY,  /* this model, but Windows shows no serial number */
	LBE_PORT_SURE
};

/* Compare a device ID of Windows, such as "USB\\VID_1DD2&PID_2444\\G111", with
 * a USB device. The last part is the serial number. If the device has none, or
 * the ID belongs to one of its interfaces ("...&PID_2444&MI_01\\7&1A2B&0&0001"),
 * Windows puts a text of its own there, with '&' in it. No Windows call is made
 * here, so that the tests run everywhere. */
enum lbe_port_match lbe_windows_match_id(const char *id, uint16_t vid,
                                         uint16_t pid, const char *serial);

#endif
