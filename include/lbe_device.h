/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2024-2026 Benjamin Vernoux
 */
#ifndef LBE_DEVICE_H
#define LBE_DEVICE_H

#include <stdint.h>
#include "lbe_error.h"
#include "lbe_transport.h"

struct lbe_device;
struct lbe_model_ops;
struct lbe_monitor_opts;

/* Three-valued fields: 1 = yes, 0 = no, LBE_UNKNOWN = the device does not
 * report it (or has not, yet). */
#define LBE_UNKNOWN (-1)

#define LBE_MAX_DEVICES 8

struct lbe_status {
	uint8_t  raw_status;
	int      gps_locked;
	int      pll_locked;
	int      antenna_ok;         /* 0 = short circuit */
	uint32_t frequency[2];
	int      frequency_exact;    /* 0: OUT1 is not a whole number of Hz */
	int      out_enabled[2];
	int      low_power[2];
	int      fll_enabled;
	int      pps_enabled;
	int      drive_ma;           /* Mini only: 8/16/24/32 */
	int      signal_loss_count;  /* Mini only, as in the vendor GUI */
};

/* Which device to open; zero / NULL members match anything. */
struct lbe_selector {
	uint16_t    pid;
	const char *serial;
	const char *path;
};

/* All functions return LBE_OK or a negative enum lbe_err and record a
 * message, see lbe_error.h. */

/* Attached devices matching `sel` (NULL = all). Nothing is sent to them. */
int lbe_find_devices(const struct lbe_selector *sel,
                     struct lbe_usb_info *out, int max);

/* Open the one device matching `sel`; LBE_E_AMBIGUOUS if there are several. */
int lbe_open_device(const struct lbe_selector *sel, struct lbe_device **out);
int lbe_open_found(const struct lbe_usb_info *info, struct lbe_device **out);
void lbe_close_device(struct lbe_device *dev);

const struct lbe_usb_info  *lbe_get_info(const struct lbe_device *dev);
const struct lbe_model_ops *lbe_get_model(const struct lbe_device *dev);
const struct lbe_model_ops *lbe_model_by_pid(uint16_t pid);

/* Firmware version "1.09" from the USB descriptor, "" if unknown. */
void lbe_firmware_text(const struct lbe_usb_info *info, char *out, size_t n);

/* Read settings and state. On the Mini the lock state comes from a separate
 * data stream that takes up to 3 s; with want_lock = 0 it is not read and
 * gps_locked / pll_locked stay LBE_UNKNOWN there. */
int lbe_get_device_status(struct lbe_device *dev, struct lbe_status *status,
                          int want_lock);

int lbe_set_frequency(struct lbe_device *dev, int output, uint32_t frequency);
int lbe_set_frequency_temp(struct lbe_device *dev, int output, uint32_t frequency);
int lbe_set_outputs(struct lbe_device *dev, int out1, int out2);
int lbe_blink_leds(struct lbe_device *dev);
int lbe_set_pll_mode(struct lbe_device *dev, int fll_mode);
int lbe_set_1pps(struct lbe_device *dev, int enable);
int lbe_set_power_level(struct lbe_device *dev, int output, int low_power);

/* Mini only: set OUT1 drive strength to 8, 16, 24, or 32 mA. */
int lbe_set_drive_ma(struct lbe_device *dev, unsigned ma);

/* Live GPS data (UTC, position, fix, per-satellite CNR) until interrupted
 * or opts->count updates were shown. */
int lbe_monitor(struct lbe_device *dev, const struct lbe_monitor_opts *opts);

/* u-blox GPS module version (UBX-MON-VER), Mini only. */
struct lbe_gps_info {
	char sw_version[31];
	char hw_version[11];
	int  extension_count;
	char extensions[32][31];
};
int lbe_gps_info(struct lbe_device *dev, struct lbe_gps_info *info);

/* Reverse-engineering helper: claim the HID interface and hex-dump every
 * interrupt-IN frame from endpoint `ep` for `duration_ms` milliseconds.
 * Useful to check whether a device streams NMEA / UBX on the HID side. */
int lbe_rawdump(struct lbe_device *dev, uint8_t ep, int duration_ms);

#endif // LBE_DEVICE_H
