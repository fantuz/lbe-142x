/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2024-2026 Benjamin Vernoux
 */
#ifndef NMEA_MONITOR_H
#define NMEA_MONITOR_H

#include "lbe_model.h"

/* With JSON output or an update count, the monitors give up after this long
 * without GPS data. The interactive screen keeps waiting. */
#define LBE_MONITOR_TIMEOUT_MS 10000

/* Monitor for the models that send NMEA on a CDC port of their own. */
int nmea_monitor(struct lbe_transport *t, const struct lbe_usb_info *info,
                 const struct lbe_monitor_opts *opts);

#endif
