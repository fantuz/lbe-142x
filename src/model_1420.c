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

/* Legacy convention used by all LBE firmware revisions we have seen
 * on Linux: the opcode doubles as the HID Report ID. SET_REPORT goes
 * with wValue=(0x03<<8 | opcode) and USB payload = {opcode, args, ...}.
 * Status reads use the dedicated status Report ID 0x4B. */
#define LBE_STATUS_REPORT_ID 0x4B

static int send_cmd(struct lbe_transport *t, uint8_t opcode,
                    const uint8_t *args, size_t n) {
	uint8_t buf[LBE_REPORT_SIZE] = {0};
	buf[0] = opcode;
	if (args && n) {
		size_t room = LBE_REPORT_SIZE - 1;
		memcpy(&buf[1], args, n > room ? room : n);
	}
	return lbe_transport_feat_set(t, opcode, buf);
}

static int send_flag(struct lbe_transport *t, uint8_t opcode, int on) {
	uint8_t arg = on ? 0x01 : 0x00;
	return send_cmd(t, opcode, &arg, 1);
}

static int send_frequency(struct lbe_transport *t, uint8_t opcode, uint32_t hz) {
	uint8_t args[4];
	lbe_put_u32(args, hz);
	return send_cmd(t, opcode, args, sizeof args);
}

static int m1420_get_status(struct lbe_transport *t, struct lbe_status *s,
                            int want_lock) {
	(void)want_lock;  /* part of the same report */
	uint8_t buf[LBE_REPORT_SIZE] = {0};
	int rc = lbe_transport_feat_get(t, LBE_STATUS_REPORT_ID, buf);
	if (rc < 0) return rc;
	/* buf[0] is the Report ID echo; the firmware's real fields start at
	 * buf[1]. */
	if (buf[0] != LBE_STATUS_REPORT_ID)
		return lbe_fail(LBE_E_IO, "unexpected settings report (ID 0x%02X "
		                "instead of 0x%02X)", buf[0], LBE_STATUS_REPORT_ID);

	s->raw_status   = buf[1];
	s->gps_locked   = (buf[1] & LBE_GPS_LOCK_BIT) != 0;
	s->pll_locked   = (buf[1] & LBE_PLL_LOCK_BIT) != 0;
	s->antenna_ok   = (buf[1] & LBE_ANT_OK_BIT) != 0;
	s->frequency[0] = lbe_u32(&buf[6]);
	s->low_power[0] = buf[10] != 0;
	s->fll_enabled  = buf[18] != 0;
	/* out_enabled stays LBE_UNKNOWN: 1420 firmware does not mirror the
	 * outputs-enable bit back in the feature report. */
	return LBE_OK;
}

static int m1420_set_frequency(struct lbe_transport *t, int output, uint32_t hz) {
	(void)output;
	return send_frequency(t, LBE_1420_SET_F1, hz);
}

static int m1420_set_frequency_temp(struct lbe_transport *t, int output, uint32_t hz) {
	(void)output;
	return send_frequency(t, LBE_1420_SET_F1_TEMP, hz);
}

static int m1420_set_outputs(struct lbe_transport *t, int out1, int out2) {
	(void)out2;
	return send_flag(t, LBE_142X_EN_OUT, out1);
}

static int m1420_blink_leds(struct lbe_transport *t) {
	return send_cmd(t, LBE_142X_BLINK_OUT, NULL, 0);
}

static int m1420_set_pll_mode(struct lbe_transport *t, int fll_mode) {
	return send_flag(t, LBE_142X_SET_PLL, fll_mode);
}

static int m1420_set_power_level(struct lbe_transport *t, int output, int low) {
	(void)output;
	return send_flag(t, LBE_1420_SET_PWR1, low);
}

const struct lbe_model_ops lbe_ops_1420 = {
	.name               = "LBE-1420",
	.min_freq           = LBE_142X_MIN_FREQ,
	.max_freq           = LBE_1420_MAX_FREQ,
	.outputs            = 1,
	.get_status         = m1420_get_status,
	.set_frequency      = m1420_set_frequency,
	.set_frequency_temp = m1420_set_frequency_temp,
	.set_outputs        = m1420_set_outputs,
	.blink_leds         = m1420_blink_leds,
	.set_pll_mode       = m1420_set_pll_mode,
	.set_power_level    = m1420_set_power_level,
	.monitor            = nmea_monitor,
};
