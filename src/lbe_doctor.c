/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 lbe-142x contributors
 */
#include "lbe_report.h"
#include "lbe_common.h"
#include "lbe_model.h"
#include "lbe_serial.h"

#include <stdarg.h>
#include <stdio.h>

enum result { PASS, WARN, FAIL };

struct doctor {
	int             json;
	struct lbe_json j;
	int             failed;
	int             warned;
};

static void check(struct doctor *d, enum result r, const char *name,
                  const char *fmt, ...) LBE_PRINTF(4, 5);

static void check(struct doctor *d, enum result r, const char *name,
                  const char *fmt, ...) {
	static const char *const labels[] = { "OK  ", "WARN", "FAIL" };
	static const char *const keys[]   = { "ok", "warn", "fail" };
	char text[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(text, sizeof text, fmt, ap);
	va_end(ap);

	if (r == FAIL) d->failed++;
	if (r == WARN) d->warned++;
	if (d->json) {
		json_obj(&d->j, NULL);
		json_str(&d->j, "check", name);
		json_str(&d->j, "result", keys[r]);
		json_str(&d->j, "detail", text);
		json_obj_end(&d->j);
	} else {
		printf("  [%s] %-9s %s\n", labels[r], name, text);
	}
}

static void check_device(struct doctor *d, const struct lbe_usb_info *info) {
	const struct lbe_model_ops *m = lbe_model_by_pid(info->pid);
	struct lbe_device *dev;
	struct lbe_status st;
	int rc = lbe_open_found(info, &dev);
	if (rc < 0) {
		check(d, FAIL, "access", "%s", lbe_error_text());
		return;
	}
	check(d, PASS, "access", "%s can be opened", info->path);

	rc = lbe_get_device_status(dev, &st, 1);
	lbe_close_device(dev);
	if (rc < 0) {
		check(d, FAIL, "settings", "%s", lbe_error_text());
		return;
	}
	if (st.frequency[0] < m->min_freq || st.frequency[0] > m->max_freq)
		check(d, WARN, "settings", "OUT1 reads %u Hz, outside the range of the %s",
		      st.frequency[0], m->name);
	else if (m->outputs > 1)
		check(d, PASS, "settings", "OUT1 %u Hz, OUT2 %u Hz",
		      st.frequency[0], st.frequency[1]);
	else
		check(d, PASS, "settings", "OUT1 %u Hz", st.frequency[0]);

	if (st.antenna_ok >= 0)
		check(d, st.antenna_ok ? PASS : FAIL, "antenna", "%s", st.antenna_ok
		      ? "no short circuit (an unplugged antenna is not detected)"
		      : "short circuit on the antenna input");
	if (st.gps_locked < 0)
		check(d, WARN, "gps", "the device sent no data, so the lock is unknown");
	else
		check(d, st.gps_locked ? PASS : FAIL, "gps", "%s", st.gps_locked
		      ? "locked" : "not locked: check the antenna and its view of the sky");
	if (st.pll_locked >= 0)
		check(d, st.pll_locked ? PASS : FAIL, "pll", "%s",
		      st.pll_locked ? "locked" : "not locked: the output frequency is not disciplined");

#ifndef _WIN32
	/* The Mini sends its GPS data over HID instead. */
	if (info->pid != PID_LBE_MINI) {
		char port[128];
		if (lbe_serial_find(info, port, sizeof port) == LBE_OK)
			check(d, PASS, "gps port", "%s", port);
		else
			check(d, WARN, "gps port", "none found, --monitor will not work");
	}
#endif
}

int lbe_doctor(const struct lbe_selector *sel, int json) {
	struct doctor d = { .json = json };
	struct lbe_usb_info found[LBE_MAX_DEVICES];
	int n = lbe_find_devices(sel, found, LBE_MAX_DEVICES);

	json_init(&d.j, stdout);
	if (json) {
		json_obj(&d.j, NULL);
		json_str(&d.j, "version", LBE_VERSION);
		json_arr(&d.j, "devices");
	}
	for (int i = 0; i < n; i++) {
		if (json) {
			json_obj(&d.j, NULL);
			report_device_json(&d.j, &found[i]);
			json_arr(&d.j, "checks");
		} else {
			report_device_text(&found[i]);
		}
		check_device(&d, &found[i]);
		if (json) {
			json_arr_end(&d.j);
			json_obj_end(&d.j);
		}
	}
	if (n == 0)
		lbe_fail(LBE_E_NOT_FOUND, "no LBE device found. Check the USB cable, and "
		         "that the computer lists a USB device with ID 1dd2");
	int exit_code = n <= 0 || d.failed ? LBE_EXIT_DEVICE : LBE_EXIT_OK;

	if (json) {
		json_arr_end(&d.j);
		json_int(&d.j, "failed", d.failed);
		json_int(&d.j, "warnings", d.warned);
		if (n <= 0) report_error_json(&d.j, n < 0 ? n : LBE_E_NOT_FOUND);
		json_tri(&d.j, "ok", exit_code == LBE_EXIT_OK);
		json_obj_end(&d.j);
		json_end_line(&d.j);
	} else if (n <= 0) {
		fprintf(stderr, "Error: %s\n", lbe_error_text());
	} else {
		printf("%s: %d failed, %d warnings\n", d.failed ? "FAILED" : "PASSED",
		       d.failed, d.warned);
	}
	return exit_code;
}
