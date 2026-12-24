/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2024-2026 Benjamin Vernoux
 */
#ifndef LBE_TRANSPORT_H
#define LBE_TRANSPORT_H

#include <stdint.h>
#include <stddef.h>

#define LBE_REPORT_SIZE 60
/* Shortest settings report that still holds every field we decode. */
#define LBE_REPORT_MIN  21

/* Opaque transport handle. The concrete struct lives in the
 * platform-specific transport .c file. */
struct lbe_transport;

/* What the USB descriptors say about an attached device. */
struct lbe_usb_info {
	uint16_t pid;
	uint16_t bcd_device;   /* firmware version in BCD; 0 = unknown */
	int      accessible;   /* 1 = may be opened, 0 = no permission/driver */
	char     path[128];    /* /dev/hidrawN, or usb:BUS-PORT on Windows */
	char     serial[64];   /* "" if the device reports none */
	char     product[64];
};

/* Fill `out` with the attached devices of vendor `vid` whose PID is in the
 * zero-terminated list, without sending them anything. Returns the number
 * of devices found (at most `max`) or a negative enum lbe_err. */
int lbe_transport_list(uint16_t vid, const uint16_t *pids,
                       struct lbe_usb_info *out, int max);

/* Open a device returned by lbe_transport_list(). Returns NULL and records
 * an error (*err = enum lbe_err) on failure. */
struct lbe_transport *lbe_transport_open(uint16_t vid,
                                          const struct lbe_usb_info *info,
                                          int *err);
void lbe_transport_close(struct lbe_transport *t);

/* Send a HID Feature report.
 *
 *   report_id  HID Report ID. 0 for devices without a Report ID
 *              (e.g. Mini). For 1420/1421, whose firmware reads the
 *              opcode out of the wValue low byte, pass the opcode
 *              itself.
 *   data       Full 60-byte USB payload as it will appear on the wire.
 *              For Report-ID devices the firmware echo byte lives at
 *              data[0]; for no-ID devices data[0] is the opcode.
 *
 * Internally the Linux backend translates to HIDIOCSFEATURE and the
 * Windows backend to libusb_control_transfer; both produce identical
 * USB traffic so the caller never needs to branch on platform.
 * All transfer functions return a negative enum lbe_err on failure. */
int lbe_transport_feat_set(struct lbe_transport *t, uint8_t report_id,
                            const uint8_t *data);

/* Receive a HID Feature report (LBE_REPORT_SIZE bytes into data).
 * Same report_id semantics as lbe_transport_feat_set. For Report-ID
 * devices data[0] is the ID echo; for no-ID devices data[0] is the
 * firmware's first real byte. */
int lbe_transport_feat_get(struct lbe_transport *t, uint8_t report_id,
                            uint8_t *data);

/* Claim/release the device's HID interface. Required on Windows
 * before any libusb_interrupt_transfer call. No-op on Linux (hidraw
 * already holds the device). Returns 0 on success. */
int lbe_transport_claim(struct lbe_transport *t);
void lbe_transport_release(struct lbe_transport *t);

/* Read one interrupt-IN frame from endpoint `ep`. Returns the number
 * of bytes read (up to len), 0 on timeout, negative on error. */
int lbe_transport_read_input(struct lbe_transport *t, uint8_t ep,
                              uint8_t *buf, size_t len, int timeout_ms);

#endif
