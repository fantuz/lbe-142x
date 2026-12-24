/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2024-2026 Benjamin Vernoux
 */
#ifndef LBE_MODEL_H
#define LBE_MODEL_H

#include <stdint.h>
#include "lbe_device.h"
#include "lbe_transport.h"

struct lbe_monitor_opts {
	const char *port;           /* CDC port, NULL = find it */
	int         json;           /* one JSON object per update */
	int         hide_position;
	unsigned    count;          /* stop after this many updates, 0 = never */
};

/* Each model implements this vtable and exports it as a const symbol.
 * lbe_device.c maps the USB PID to an ops pointer at open time. Operations a
 * model does not have (e.g. 1PPS on the 1420) are NULL; lbe_device.c and
 * lbe_settings.c then refuse them before anything is sent. */
struct lbe_model_ops {
	const char *name;
	uint32_t min_freq;
	uint32_t max_freq;
	int      outputs;

	/* Optional device init called once after transport open. */
	int (*init)(struct lbe_transport *t);

	/* Optional: can this frequency be generated exactly? Used to refuse a
	 * setting before the first command is sent. */
	int (*check_frequency)(uint32_t hz);

	int (*get_status)(struct lbe_transport *t, struct lbe_status *s,
	                  int want_lock);
	int (*set_frequency)(struct lbe_transport *t, int output, uint32_t hz);
	int (*set_frequency_temp)(struct lbe_transport *t, int output, uint32_t hz);
	/* out2 is ignored on single-output models. */
	int (*set_outputs)(struct lbe_transport *t, int out1, int out2);
	int (*blink_leds)(struct lbe_transport *t);
	int (*set_pll_mode)(struct lbe_transport *t, int fll_mode);
	int (*set_1pps)(struct lbe_transport *t, int enable);
	int (*set_power_level)(struct lbe_transport *t, int output, int low);

	/* Mini only: set OUT1 drive strength to one of 8/16/24/32 mA. */
	int (*set_drive_ma)(struct lbe_transport *t, unsigned ma);

	/* GPS monitor. The Mini parses UBX from HID; the others parse NMEA from
	 * the CDC port of the device `info`. */
	int (*monitor)(struct lbe_transport *t, const struct lbe_usb_info *info,
	               const struct lbe_monitor_opts *opts);

	/* One-shot UBX-MON-VER poll (u-blox SW/HW version strings), Mini only. */
	int (*gps_info)(struct lbe_transport *t, struct lbe_gps_info *info);
};

extern const struct lbe_model_ops lbe_ops_1420;
extern const struct lbe_model_ops lbe_ops_1421;
extern const struct lbe_model_ops lbe_ops_1423;
extern const struct lbe_model_ops lbe_ops_mini;

/* Little-endian u32 from a report. */
static inline uint32_t lbe_u32(const uint8_t *p) {
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint32_t lbe_u24(const uint8_t *p) {
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
}

static inline void lbe_put_u32(uint8_t *p, uint32_t v) {
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

/* Status fields every model starts from: nothing known. */
static inline void lbe_status_init(struct lbe_status *s) {
	static const struct lbe_status unknown = {
		.gps_locked = LBE_UNKNOWN, .pll_locked = LBE_UNKNOWN,
		.antenna_ok = LBE_UNKNOWN, .frequency_exact = 1,
		.out_enabled = { LBE_UNKNOWN, LBE_UNKNOWN },
		.low_power = { LBE_UNKNOWN, LBE_UNKNOWN },
		.fll_enabled = LBE_UNKNOWN, .pps_enabled = LBE_UNKNOWN,
		.drive_ma = LBE_UNKNOWN, .signal_loss_count = LBE_UNKNOWN,
	};
	*s = unknown;
}

#endif
