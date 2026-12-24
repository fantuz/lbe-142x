/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2024-2026 Benjamin Vernoux
 */
#include "lbe_report.h"
#include "lbe_model.h"
#include "lbe_common.h"
#include "lbe_platform.h"

#include <stdio.h>
#include <string.h>

int lbe_is_locked(const struct lbe_status *st) {
	return st->gps_locked == 1 && st->pll_locked == 1;
}

static const char *yes_no(int v) {
	return v < 0 ? "Unknown (no data from the device)" : v ? "Yes" : "No";
}

void report_device_text(const struct lbe_usb_info *info) {
	char fw[16];
	lbe_firmware_text(info, fw, sizeof fw);
	printf("%-9s serial %-12s firmware %-6s %s%s\n",
	       lbe_model_by_pid(info->pid)->name,
	       info->serial[0] ? info->serial : "?", fw[0] ? fw : "?", info->path,
	       info->accessible ? "" : "  (no permission, see --doctor)");
}

void report_device_json(struct lbe_json *j, const struct lbe_usb_info *info) {
	char fw[16], id[16];
	lbe_firmware_text(info, fw, sizeof fw);
	snprintf(id, sizeof id, "%04x:%04x", VID_LBE, info->pid);
	json_str(j, "model", lbe_model_by_pid(info->pid)->name);
	json_str(j, "usb_id", id);
	json_str(j, "serial", info->serial);
	json_str(j, "firmware", fw);
	json_str(j, "product", info->product);
	json_str(j, "path", info->path);
	json_tri(j, "accessible", info->accessible);
}

void report_status_text(const struct lbe_model_ops *m, const struct lbe_status *st) {
	printf("Device Status (0x%02X):\n", st->raw_status);
	printf("  GPS Lock: %s\n", yes_no(st->gps_locked));
	printf("  PLL Lock: %s\n", yes_no(st->pll_locked));
	/* Antenna status is not decodable on the Mini feature report -- the
	 * vendor UI does not expose it either. */
	if (st->antenna_ok >= 0)
		printf("  Antenna: %s\n", st->antenna_ok ? "OK" : "Short Circuit");

	const char *enabled = "Not reported by this model";
	if (m->outputs > 1 && st->out_enabled[0] != st->out_enabled[1])
		enabled = st->out_enabled[0] ? "OUT1 only" : "OUT2 only";
	else if (st->out_enabled[0] >= 0)
		enabled = st->out_enabled[0] ? "Yes" : "No";
	printf("  Output(s) Enabled: %s\n", enabled);

	printf("  OUT1 Frequency: %u Hz%s\n", st->frequency[0],
	       st->frequency_exact ? "" : " (rounded down)");
	if (st->drive_ma >= 0)
		printf("  OUT1 Drive Strength: %dmA\n", st->drive_ma);
	if (st->signal_loss_count >= 0)
		printf("  Signal loss count: %d\n", st->signal_loss_count);
	if (st->low_power[0] >= 0)
		printf("  OUT1 Power Level: %s\n", st->low_power[0] ? "Low" : "Normal");
	if (m->outputs > 1) {
		printf("  OUT2 Frequency: %u Hz\n", st->frequency[1]);
		printf("  OUT2 Power Level: %s\n", st->low_power[1] ? "Low" : "Normal");
	}
	if (st->pps_enabled >= 0)
		printf("  1PPS on OUT1: %s\n", st->pps_enabled ? "Enabled" : "Disabled");
	if (st->fll_enabled >= 0)
		printf("  Mode: %s\n", st->fll_enabled ? "FLL" : "PLL");
}

void report_status_json(struct lbe_json *j, const struct lbe_model_ops *m,
                        const struct lbe_status *st) {
	json_obj(j, "status");
	json_tri(j, "locked", lbe_is_locked(st));
	json_tri(j, "gps_lock", st->gps_locked);
	json_tri(j, "pll_lock", st->pll_locked);
	json_tri(j, "antenna_ok", st->antenna_ok);
	json_str(j, "mode", st->fll_enabled < 0 ? NULL : st->fll_enabled ? "FLL" : "PLL");
	if (st->signal_loss_count >= 0)
		json_int(j, "signal_loss_count", st->signal_loss_count);
	json_int(j, "raw", st->raw_status);
	json_obj_end(j);

	json_arr(j, "outputs");
	for (int i = 0; i < m->outputs; i++) {
		json_obj(j, NULL);
		json_int(j, "output", i + 1);
		json_tri(j, "enabled", st->out_enabled[i]);
		json_int(j, "frequency_hz", st->frequency[i]);
		if (i == 0 && !st->frequency_exact) json_tri(j, "frequency_exact", 0);
		if (st->drive_ma >= 0) json_int(j, "drive_ma", st->drive_ma);
		else                   json_tri(j, "low_power", st->low_power[i]);
		if (i == 0 && st->pps_enabled >= 0) json_tri(j, "pps", st->pps_enabled);
		json_obj_end(j);
	}
	json_arr_end(j);
}

static const char *locked_word(int v) {
	return v < 0 ? "unknown" : v ? "locked" : "UNLOCKED";
}

void report_status_line(const struct lbe_usb_info *info, const struct lbe_status *st) {
	char now[32];
	const struct lbe_model_ops *m = lbe_model_by_pid(info->pid);
	lbe_utc_now(now, sizeof now);
	printf("%s %s %s  GPS %s  PLL %s  OUT1 %u Hz", now, m->name,
	       info->serial[0] ? info->serial : info->path,
	       locked_word(st->gps_locked), locked_word(st->pll_locked), st->frequency[0]);
	if (m->outputs > 1) printf("  OUT2 %u Hz", st->frequency[1]);
	if (st->antenna_ok == 0) printf("  ANTENNA SHORT CIRCUIT");
	printf("\n");
	fflush(stdout);
}

/* The wording of v1.2, which people may be matching on. */
static void change_text(enum lbe_setting k, uint32_t v, char *out, size_t n) {
	switch (k) {
	case LBE_SET_F1:
	case LBE_SET_F2:
		snprintf(out, n, "Setting OUT%d frequency and saving to flash: %u Hz",
		         k == LBE_SET_F1 ? 1 : 2, v);
		break;
	case LBE_SET_F1T:
	case LBE_SET_F2T:
		snprintf(out, n, "Setting OUT%d temporary frequency: %u Hz",
		         k == LBE_SET_F1T ? 1 : 2, v);
		break;
	case LBE_SET_OUT1:
	case LBE_SET_OUT2:
		snprintf(out, n, "Set OUT%d to %s", k == LBE_SET_OUT1 ? 1 : 2,
		         v ? "enabled" : "disabled");
		break;
	case LBE_SET_PLL:
		snprintf(out, n, "Set %s mode", v ? "FLL" : "PLL");
		break;
	case LBE_SET_PPS:
		snprintf(out, n, "Set 1PPS on OUT1 to %s", v ? "enabled" : "disabled");
		break;
	case LBE_SET_PWR1:
	case LBE_SET_PWR2:
		snprintf(out, n, "Set OUT%d power to %s", k == LBE_SET_PWR1 ? 1 : 2,
		         v ? "low" : "normal");
		break;
	default:
		snprintf(out, n, "Set OUT1 drive strength to %u mA", v);
		break;
	}
}

void report_changes_text(const struct lbe_change *c, int count) {
	for (int i = 0; i < count; i++) {
		char what[96];
		change_text(c[i].setting, c[i].value, what, sizeof what);
		printf("  %s", what);
		switch (c[i].state) {
		case LBE_CHANGE_PLANNED:      printf(" (dry run, not sent)"); break;
		case LBE_CHANGE_CONFIRMED:    printf(" - confirmed"); break;
		case LBE_CHANGE_NOT_REPORTED: printf(" - sent, this model cannot confirm it"); break;
		case LBE_CHANGE_DIFFERENT:
			printf(" - NOT CONFIRMED, the device reports %u", c[i].reported);
			break;
		case LBE_CHANGE_SENT:         printf(" - sent, not checked"); break;
		}
		printf("\n");
	}
}

void report_changes_json(struct lbe_json *j, const struct lbe_change *c, int count) {
	json_arr(j, "changes");
	for (int i = 0; i < count; i++) {
		json_obj(j, NULL);
		json_str(j, "setting", lbe_setting_name(c[i].setting));
		json_int(j, "value", c[i].value);
		json_str(j, "result", lbe_change_state_name(c[i].state));
		if (c[i].state == LBE_CHANGE_DIFFERENT)
			json_int(j, "reported", c[i].reported);
		json_obj_end(j);
	}
	json_arr_end(j);
}

void report_error_json(struct lbe_json *j, int code) {
	json_obj(j, "error");
	json_str(j, "code", lbe_error_name(code));
	json_str(j, "message", lbe_error_text());
	json_obj_end(j);
}
