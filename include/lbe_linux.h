/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 lbe-142x contributors
 */
#ifndef LBE_LINUX_H
#define LBE_LINUX_H

#include <stddef.h>
#include <stdint.h>
#include "lbe_transport.h"

/* sysfs lookups behind lbe_transport_list() and lbe_serial_find(), with the
 * roots ("/sys", "/dev") as parameters so the tests can use a copy. */
int lbe_linux_scan(const char *sys, const char *dev, uint16_t vid,
                   const uint16_t *pids, struct lbe_usb_info *out, int max);
int lbe_linux_find_tty(const char *sys, const char *dev, uint16_t vid,
                       uint16_t pid, const char *serial, char *out, size_t n);

#endif
