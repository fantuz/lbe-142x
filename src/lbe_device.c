/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2024-2026 Benjamin Vernoux
 */
#include "lbe_device.h"
#include "lbe_common.h"
#include "lbe_transport.h"
#include "lbe_model.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct lbe_device {
	struct lbe_transport *transport;
	const struct lbe_model_ops *ops;
	struct lbe_usb_info info;
};

const struct lbe_model_ops *lbe_model_by_pid(uint16_t pid) {
	switch (pid) {
	case PID_LBE_1420: return &lbe_ops_1420;
	case PID_LBE_1421: return &lbe_ops_1421;
	case PID_LBE_1423: return &lbe_ops_1423;
	case PID_LBE_MINI: return &lbe_ops_mini;
	default:           return NULL;
	}
}

void lbe_firmware_text(const struct lbe_usb_info *info, char *out, size_t n) {
	/* bcdDevice is binary coded decimal: 0x0109 is version 1.09. */
	if (info->bcd_device)
		snprintf(out, n, "%x.%02x", info->bcd_device >> 8,
		         info->bcd_device & 0xFFu);
	else if (n)
		out[0] = '\0';
}

int lbe_find_devices(const struct lbe_selector *sel,
                     struct lbe_usb_info *out, int max) {
	static const uint16_t pids[] = {
		PID_LBE_1420, PID_LBE_1421, PID_LBE_1423, PID_LBE_MINI, 0
	};
	int n = lbe_transport_list(VID_LBE, pids, out, max);
	if (n <= 0 || !sel) return n;

	int kept = 0;
	for (int i = 0; i < n; i++) {
		if (sel->pid && sel->pid != out[i].pid) continue;
		if (sel->serial && strcmp(sel->serial, out[i].serial) != 0) continue;
		if (sel->path && strcmp(sel->path, out[i].path) != 0) continue;
		if (kept != i) out[kept] = out[i];
		kept++;
	}
	return kept;
}

int lbe_open_device(const struct lbe_selector *sel, struct lbe_device **out) {
	struct lbe_usb_info found[LBE_MAX_DEVICES];
	int n = lbe_find_devices(sel, found, LBE_MAX_DEVICES);
	*out = NULL;
	if (n < 0) return n;
	if (n == 0) {
		int any = sel && (sel->pid || sel->serial || sel->path);
		return lbe_fail(LBE_E_NOT_FOUND, any
			? "no LBE device matches the selection, see --list"
			: "no LBE-1420, 1421, 1423 or Mini found");
	}
	if (n > 1) {
		char names[400] = "";
		size_t len = 0;
		for (int i = 0; i < n && len < sizeof names; i++) {
			int w = snprintf(names + len, sizeof names - len, "%s%s %s at %s",
			                 i ? ", " : "", lbe_model_by_pid(found[i].pid)->name,
			                 found[i].serial[0] ? found[i].serial : "(no serial)",
			                 found[i].path);
			if (w < 0) break;
			len += (size_t)w;
		}
		return lbe_fail(LBE_E_AMBIGUOUS, "%d devices match, choose one with "
		                "--serial, --device or --pid: %s", n, names);
	}
	return lbe_open_found(&found[0], out);
}

int lbe_open_found(const struct lbe_usb_info *info, struct lbe_device **out) {
	int err = LBE_OK;
	*out = NULL;
	const struct lbe_model_ops *ops = lbe_model_by_pid(info->pid);
	if (!ops) return lbe_fail(LBE_E_UNSUPPORTED, "unknown model 0x%04x", info->pid);

	struct lbe_device *dev = calloc(1, sizeof *dev);
	if (!dev) return lbe_fail(LBE_E_IO, "out of memory");
	dev->ops = ops;
	dev->info = *info;
	dev->transport = lbe_transport_open(VID_LBE, info, &err);
	if (!dev->transport) {
		free(dev);
		return err;
	}
	if (ops->init && (err = ops->init(dev->transport)) < 0) {
		lbe_close_device(dev);
		return err;
	}
	*out = dev;
	return LBE_OK;
}

void lbe_close_device(struct lbe_device *dev) {
	if (!dev) return;
	lbe_transport_close(dev->transport);
	free(dev);
}

const struct lbe_usb_info *lbe_get_info(const struct lbe_device *dev) {
	return &dev->info;
}

const struct lbe_model_ops *lbe_get_model(const struct lbe_device *dev) {
	return dev->ops;
}

static int unsupported(const struct lbe_device *dev, const char *what) {
	return lbe_fail(LBE_E_UNSUPPORTED, "the %s has no %s", dev->ops->name, what);
}

static int bad_output(const struct lbe_device *dev, int output) {
	if (output >= 1 && output <= dev->ops->outputs) return LBE_OK;
	return lbe_fail(LBE_E_UNSUPPORTED, "the %s has no output %d",
	                dev->ops->name, output);
}

int lbe_get_device_status(struct lbe_device *dev, struct lbe_status *s,
                          int want_lock) {
	lbe_status_init(s);
	return dev->ops->get_status(dev->transport, s, want_lock);
}

int lbe_set_frequency(struct lbe_device *dev, int output, uint32_t hz) {
	int rc = bad_output(dev, output);
	return rc < 0 ? rc : dev->ops->set_frequency(dev->transport, output, hz);
}

int lbe_set_frequency_temp(struct lbe_device *dev, int output, uint32_t hz) {
	if (!dev->ops->set_frequency_temp) return unsupported(dev, "temporary frequency");
	int rc = bad_output(dev, output);
	return rc < 0 ? rc : dev->ops->set_frequency_temp(dev->transport, output, hz);
}

int lbe_set_outputs(struct lbe_device *dev, int out1, int out2) {
	return dev->ops->set_outputs(dev->transport, out1, out2);
}

int lbe_blink_leds(struct lbe_device *dev) {
	return dev->ops->blink_leds(dev->transport);
}

int lbe_set_pll_mode(struct lbe_device *dev, int fll_mode) {
	if (!dev->ops->set_pll_mode) return unsupported(dev, "PLL/FLL mode setting");
	return dev->ops->set_pll_mode(dev->transport, fll_mode);
}

int lbe_set_1pps(struct lbe_device *dev, int enable) {
	if (!dev->ops->set_1pps) return unsupported(dev, "1PPS setting");
	return dev->ops->set_1pps(dev->transport, enable);
}

int lbe_set_power_level(struct lbe_device *dev, int output, int low) {
	if (!dev->ops->set_power_level) return unsupported(dev, "power level setting");
	int rc = bad_output(dev, output);
	return rc < 0 ? rc : dev->ops->set_power_level(dev->transport, output, low);
}

int lbe_set_drive_ma(struct lbe_device *dev, unsigned ma) {
	if (!dev->ops->set_drive_ma) return unsupported(dev, "drive strength setting");
	return dev->ops->set_drive_ma(dev->transport, ma);
}

int lbe_monitor(struct lbe_device *dev, const struct lbe_monitor_opts *opts) {
	if (!dev->ops->monitor) return unsupported(dev, "GPS monitor");
	return dev->ops->monitor(dev->transport, &dev->info, opts);
}

int lbe_gps_info(struct lbe_device *dev, struct lbe_gps_info *info) {
	if (!dev->ops->gps_info) return unsupported(dev, "GPS module query");
	memset(info, 0, sizeof *info);
	return dev->ops->gps_info(dev->transport, info);
}

int lbe_rawdump(struct lbe_device *dev, uint8_t ep, int duration_ms) {
	int rc = lbe_transport_claim(dev->transport);
	if (rc < 0) return rc;
	int elapsed = 0;
	int frames = 0;
	int total_bytes = 0;
	printf("Dumping interrupt-IN from EP 0x%02X for %d ms...\n",
	       ep, duration_ms);
	while (elapsed < duration_ms) {
		uint8_t buf[64];
		int got = lbe_transport_read_input(dev->transport, ep, buf,
		                                    sizeof buf, 200);
		elapsed += 200;
		if (got <= 0) continue;
		frames++;
		total_bytes += got;
		printf("[%4d] ", frames);
		for (int i = 0; i < got && i < 32; i++) printf("%02X ", buf[i]);
		if (got > 32) printf("... ");
		printf("| ");
		for (int i = 0; i < got && i < 32; i++) {
			unsigned char c = buf[i];
			putchar((c >= 0x20 && c < 0x7F) ? (char)c : '.');
		}
		printf("\n");
	}
	printf("Total: %d frames, %d bytes in %d ms\n",
	       frames, total_bytes, duration_ms);
	return LBE_OK;
}
