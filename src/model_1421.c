/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2024-2026 Benjamin Vernoux
 */
#include "lbe_common.h"
#include "lbe_model.h"
#include "lbe_transport.h"
#include "nmea_monitor.h"

#include <stdint.h>
#include <string.h>

/* Same wire convention as LBE-1420: opcode doubles as the HID Report ID
 * and the USB payload is {opcode, args, ...}. Status reads use the
 * dedicated status Report ID 0x4B. The 1421 layout differs from the
 * 1420 layout in the status report (frequency2, per-output power) and
 * in the frequency commands (u32 at buf[5..8] rather than buf[1..4]). */
#define LBE_STATUS_REPORT_ID 0x4B

static int send_cmd(struct lbe_transport *t, uint8_t opcode,
                    const uint8_t *args, size_t args_offset, size_t n) {
	uint8_t buf[LBE_REPORT_SIZE] = {0};
	buf[0] = opcode;
	if (args && n) {
		size_t room = LBE_REPORT_SIZE - args_offset;
		memcpy(&buf[args_offset], args, n > room ? room : n);
	}
	return lbe_transport_feat_set(t, opcode, buf);
}

static int send_flag(struct lbe_transport *t, uint8_t opcode, int on) {
	uint8_t arg = on ? 0x01 : 0x00;
	return send_cmd(t, opcode, &arg, 1, 1);
}

static int m1421_get_status(struct lbe_transport *t, struct lbe_status *s,
                            int want_lock) {
	(void)want_lock;  /* part of the same report */
	uint8_t buf[LBE_REPORT_SIZE] = {0};
	int rc = lbe_transport_feat_get(t, LBE_STATUS_REPORT_ID, buf);
	if (rc < 0) return rc;
	if (buf[0] != LBE_STATUS_REPORT_ID)
		return lbe_fail(LBE_E_IO, "unexpected settings report (ID 0x%02X "
		                "instead of 0x%02X)", buf[0], LBE_STATUS_REPORT_ID);

	s->raw_status     = buf[1];
	s->gps_locked     = (buf[1] & LBE_GPS_LOCK_BIT) != 0;
	s->pll_locked     = (buf[1] & LBE_PLL_LOCK_BIT) != 0;
	s->antenna_ok     = (buf[1] & LBE_ANT_OK_BIT) != 0;
	s->out_enabled[0] = (buf[1] & LBE_OUT1_EN_BIT) != 0;
	s->out_enabled[1] = (buf[1] & LBE_OUT2_EN_BIT) != 0;
	s->pps_enabled    = (buf[1] & LBE_PPS_EN_BIT) != 0;
	s->frequency[0]   = lbe_u32(&buf[6]);
	s->frequency[1]   = lbe_u32(&buf[14]);
	s->fll_enabled    = buf[18] != 0;
	s->low_power[0]   = buf[19] != 0;
	s->low_power[1]   = buf[20] != 0;
	return LBE_OK;
}

static int send_frequency(struct lbe_transport *t, uint8_t opcode, uint32_t hz) {
	uint8_t args[4];
	lbe_put_u32(args, hz);
	/* 1421 places the u32 at byte offset 5 of the payload, not 1. */
	return send_cmd(t, opcode, args, 5, sizeof args);
}

static int m1421_set_frequency(struct lbe_transport *t, int output, uint32_t hz) {
	return send_frequency(t, output == 2 ? LBE_1421_SET_F2 : LBE_1421_SET_F1, hz);
}

static int m1421_set_frequency_temp(struct lbe_transport *t, int output, uint32_t hz) {
	return send_frequency(t, output == 2 ? LBE_1421_SET_F2_TEMP
	                                     : LBE_1421_SET_F1_TEMP, hz);
}

static int m1421_set_outputs(struct lbe_transport *t, int out1, int out2) {
	/* 0x03 = both on, 0x00 = both off. For a single output the bits are
	 * crossed: 0x02 switches OUT1 and 0x01 switches OUT2, as observed on
	 * LBE-1421 firmware 1.09 by Mario Haustein (hamarituc/lbgpsdo). */
	uint8_t arg = (uint8_t)((out1 ? 0x02 : 0x00) | (out2 ? 0x01 : 0x00));
	return send_cmd(t, LBE_142X_EN_OUT, &arg, 1, 1);
}

static int m1421_blink_leds(struct lbe_transport *t) {
	return send_cmd(t, LBE_142X_BLINK_OUT, NULL, 1, 0);
}

static int m1421_set_pll_mode(struct lbe_transport *t, int fll_mode) {
	return send_flag(t, LBE_142X_SET_PLL, fll_mode);
}

static int m1421_set_1pps(struct lbe_transport *t, int enable) {
	return send_flag(t, LBE_1421_SET_PPS, enable);
}

static int m1421_set_power_level(struct lbe_transport *t, int output, int low) {
	return send_flag(t, output == 2 ? LBE_1421_SET_PWR2 : LBE_1421_SET_PWR1, low);
}

/* The 1423 shares the 1421 wire format until we capture evidence of a
 * difference. */
#define M1421_OPS(model_name) {                             \
	.name               = model_name,                       \
	.min_freq           = LBE_142X_MIN_FREQ,                \
	.max_freq           = LBE_1421_MAX_FREQ,                \
	.outputs            = 2,                                \
	.get_status         = m1421_get_status,                 \
	.set_frequency      = m1421_set_frequency,              \
	.set_frequency_temp = m1421_set_frequency_temp,         \
	.set_outputs        = m1421_set_outputs,                \
	.blink_leds         = m1421_blink_leds,                 \
	.set_pll_mode       = m1421_set_pll_mode,               \
	.set_1pps           = m1421_set_1pps,                   \
	.set_power_level    = m1421_set_power_level,            \
	.monitor            = nmea_monitor,                     \
}

const struct lbe_model_ops lbe_ops_1421 = M1421_OPS("LBE-1421");
const struct lbe_model_ops lbe_ops_1423 = M1421_OPS("LBE-1423");
