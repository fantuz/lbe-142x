/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2024-2026 Benjamin Vernoux
 */
#ifdef _WIN32

#include "lbe_transport.h"
#include "lbe_error.h"

#include <libusb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#define LBE_CTRL_TIMEOUT_MS 5000

/* On Windows, the first control transfers right after libusb_open /
 * libusb_claim_interface can race with the HID stack finishing its own
 * post-enumerate handshake and return LIBUSB_ERROR_IO or ERROR_PIPE.
 * Retry a small number of times with a short backoff before surfacing
 * the error to the user. */
#define LBE_CTRL_RETRY_MAX     3
#define LBE_CTRL_RETRY_SLEEP_MS 20

static int ctrl_transfer_retry(libusb_device_handle *h, uint8_t bmReq,
                                uint8_t bRequest, uint16_t wValue,
                                uint16_t wIndex, uint8_t *buf, uint16_t len,
                                unsigned timeout_ms) {
	int rc = 0;
	for (int attempt = 0; attempt < LBE_CTRL_RETRY_MAX; attempt++) {
		rc = libusb_control_transfer(h, bmReq, bRequest, wValue, wIndex,
		                              buf, len, timeout_ms);
		if (rc >= 0) return rc;
		if (rc != LIBUSB_ERROR_IO && rc != LIBUSB_ERROR_PIPE) break;
		/* Skip the backoff on the last iteration -- it would be wasted
		 * wall-clock on the terminal-failure path. */
		if (attempt + 1 < LBE_CTRL_RETRY_MAX)
			Sleep(LBE_CTRL_RETRY_SLEEP_MS);
	}
	return rc;
}

#ifndef LIBUSB_REQUEST_GET_REPORT
#define LIBUSB_REQUEST_GET_REPORT 0x01
#endif
#ifndef LIBUSB_REQUEST_SET_REPORT
#define LIBUSB_REQUEST_SET_REPORT 0x09
#endif
#ifndef LIBUSB_REPORT_TYPE_FEATURE
#define LIBUSB_REPORT_TYPE_FEATURE 0x03
#endif

struct lbe_transport {
	libusb_device_handle *handle;
	int interface_claimed;
};

static int libusb_users = 0;

static int usb_ref(void) {
	if (libusb_users == 0) {
		int rc = libusb_init(NULL);
		if (rc < 0)
			return lbe_fail(LBE_E_IO, "libusb_init: %s", libusb_error_name(rc));
	}
	libusb_users++;
	return LBE_OK;
}

static void usb_unref(void) {
	if (libusb_users > 0 && --libusb_users == 0) libusb_exit(NULL);
}

/* "usb:BUS-PORT.PORT": stays the same while the device stays plugged in. */
static void device_path(libusb_device *d, char *out, size_t n) {
	uint8_t ports[8];
	int count = libusb_get_port_numbers(d, ports, (int)sizeof ports);
	int len = snprintf(out, n, "usb:%u", libusb_get_bus_number(d));
	for (int i = 0; i < count && len > 0 && (size_t)len < n; i++)
		len += snprintf(out + len, n - (size_t)len, "%c%u",
		                i ? '.' : '-', ports[i]);
	if (count <= 0 && len > 0 && (size_t)len < n)
		snprintf(out + len, n - (size_t)len, "@%u",
		         libusb_get_device_address(d));
}

static void read_string(libusb_device_handle *h, uint8_t index,
                        char *out, size_t n) {
	unsigned char buf[128];
	out[0] = '\0';
	if (!index) return;
	int got = libusb_get_string_descriptor_ascii(h, index, buf,
	                                             (int)sizeof buf);
	size_t i = 0;
	for (; got > 0 && i < (size_t)got && buf[i] && i + 1 < n; i++)
		out[i] = (buf[i] >= 0x20 && buf[i] < 0x7F) ? (char)buf[i] : '?';
	out[i] = '\0';
}

int lbe_transport_list(uint16_t vid, const uint16_t *pids,
                       struct lbe_usb_info *out, int max) {
	int rc = usb_ref();
	if (rc < 0) return rc;
	libusb_device **devs;
	ssize_t cnt = libusb_get_device_list(NULL, &devs);
	if (cnt < 0) {
		usb_unref();
		return lbe_fail(LBE_E_IO, "libusb_get_device_list: %s",
		                libusb_error_name((int)cnt));
	}

	int n = 0;
	for (ssize_t i = 0; i < cnt && n < max; i++) {
		struct libusb_device_descriptor desc;
		if (libusb_get_device_descriptor(devs[i], &desc) < 0) continue;
		if (desc.idVendor != vid) continue;
		const uint16_t *p = pids;
		while (*p && *p != desc.idProduct) p++;
		if (!*p) continue;

		struct lbe_usb_info *info = &out[n++];
		memset(info, 0, sizeof *info);
		info->pid = desc.idProduct;
		info->bcd_device = desc.bcdDevice;
		device_path(devs[i], info->path, sizeof info->path);
		libusb_device_handle *h = NULL;
		if (libusb_open(devs[i], &h) == 0) {
			info->accessible = 1;
			read_string(h, desc.iSerialNumber, info->serial, sizeof info->serial);
			read_string(h, desc.iProduct, info->product, sizeof info->product);
			libusb_close(h);
		}
	}
	libusb_free_device_list(devs, 1);
	usb_unref();
	return n;
}

struct lbe_transport *lbe_transport_open(uint16_t vid,
                                          const struct lbe_usb_info *info,
                                          int *err) {
	*err = usb_ref();
	if (*err < 0) return NULL;

	libusb_device **devs;
	ssize_t cnt = libusb_get_device_list(NULL, &devs);
	if (cnt < 0) {
		*err = lbe_fail(LBE_E_IO, "libusb_get_device_list: %s",
		                libusb_error_name((int)cnt));
		usb_unref();
		return NULL;
	}

	libusb_device_handle *h = NULL;
	int rc = LIBUSB_ERROR_NO_DEVICE;
	for (ssize_t i = 0; i < cnt; i++) {
		struct libusb_device_descriptor desc;
		char path[sizeof info->path];
		if (libusb_get_device_descriptor(devs[i], &desc) < 0) continue;
		if (desc.idVendor != vid || desc.idProduct != info->pid) continue;
		device_path(devs[i], path, sizeof path);
		if (strcmp(path, info->path) != 0) continue;
		rc = libusb_open(devs[i], &h);
		break;
	}
	libusb_free_device_list(devs, 1);

	struct lbe_transport *t = NULL;
	if (rc < 0) {
		*err = lbe_fail(rc == LIBUSB_ERROR_ACCESS ? LBE_E_ACCESS :
		                rc == LIBUSB_ERROR_NO_DEVICE ? LBE_E_NOT_FOUND : LBE_E_IO,
		                "cannot open %s: %s. Close other programs that use the "
		                "device", info->path, libusb_error_name(rc));
	} else if ((t = calloc(1, sizeof *t)) == NULL) {
		libusb_close(h);
		*err = lbe_fail(LBE_E_IO, "out of memory");
	}
	if (!t) {
		usb_unref();
		return NULL;
	}
	t->handle = h;
	return t;
}

void lbe_transport_close(struct lbe_transport *t) {
	if (!t) return;
	if (t->interface_claimed) libusb_release_interface(t->handle, 0);
	libusb_close(t->handle);
	free(t);
	usb_unref();
}

/* libusb on Windows (WinUSB backend) reads/writes the FULL HID max-packet
 * buffer for feature transfers -- 64 bytes on these devices -- even when
 * wLength < 64. Passing a 60-byte stack buffer makes it read 4 bytes past
 * the end of the caller's buffer, which MSVC /GS detects as a stack cookie
 * corruption (STATUS_STACK_BUFFER_OVERRUN / 0xC0000409). Copy into a local
 * 64-byte buffer first and pass that to libusb. wLength stays at
 * LBE_REPORT_SIZE so the wire traffic matches the vendor GUI. */
#define LBE_WIN_XFER_BUF 64
#define LBE_WIN_RX_STAGE 256

int lbe_transport_feat_set(struct lbe_transport *t, uint8_t report_id,
                            const uint8_t *data) {
	uint8_t xfer[LBE_WIN_XFER_BUF] = {0};
	memcpy(xfer, data, LBE_REPORT_SIZE);
	uint16_t wValue = ((uint16_t)LIBUSB_REPORT_TYPE_FEATURE << 8) | report_id;
	uint8_t bmRequestType = (uint8_t)LIBUSB_ENDPOINT_OUT
	                      | (uint8_t)LIBUSB_REQUEST_TYPE_CLASS
	                      | (uint8_t)LIBUSB_RECIPIENT_INTERFACE;
	int rc = ctrl_transfer_retry(t->handle, bmRequestType,
			LIBUSB_REQUEST_SET_REPORT, wValue, 0x0000,
			xfer, LBE_REPORT_SIZE,
			LBE_CTRL_TIMEOUT_MS);
	if (rc < 0)
		return lbe_fail(rc == LIBUSB_ERROR_TIMEOUT ? LBE_E_TIMEOUT : LBE_E_IO,
		                "sending command 0x%02X failed: %s",
		                data[0], libusb_error_name(rc));
	return 0;
}

int lbe_transport_feat_get(struct lbe_transport *t, uint8_t report_id,
                            uint8_t *data) {
	uint8_t xfer[LBE_WIN_XFER_BUF] = {0};
	uint16_t wValue = ((uint16_t)LIBUSB_REPORT_TYPE_FEATURE << 8) | report_id;
	uint8_t bmRequestType = (uint8_t)LIBUSB_ENDPOINT_IN
	                      | (uint8_t)LIBUSB_REQUEST_TYPE_CLASS
	                      | (uint8_t)LIBUSB_RECIPIENT_INTERFACE;
	int rc = ctrl_transfer_retry(t->handle, bmRequestType,
			LIBUSB_REQUEST_GET_REPORT, wValue, 0x0000,
			xfer, LBE_WIN_XFER_BUF,
			LBE_CTRL_TIMEOUT_MS);
	if (rc < 0)
		return lbe_fail(rc == LIBUSB_ERROR_TIMEOUT ? LBE_E_TIMEOUT : LBE_E_IO,
		                "reading the settings failed: %s", libusb_error_name(rc));
	/* For numbered-RID devices (LBE-1420/1421/1423, RID 0x4B and opcode
	 * RIDs), WinUSB returns one extra prefix byte ahead of the firmware's
	 * RID echo that Linux hidraw does not surface. Skip it so the byte
	 * offsets the model code uses match between platforms. Mini (implicit
	 * RID 0) has no such prefix. */
	size_t skip = (report_id != 0) ? 1u : 0u;
	memcpy(data, xfer + skip, LBE_REPORT_SIZE);
	return 0;
}

int lbe_transport_claim(struct lbe_transport *t) {
	if (!t || t->interface_claimed) return 0;
	int rc = libusb_claim_interface(t->handle, 0);
	if (rc == 0) { t->interface_claimed = 1; return 0; }
	return lbe_fail(rc == LIBUSB_ERROR_BUSY ? LBE_E_ACCESS : LBE_E_IO,
	                "claiming the USB interface failed: %s", libusb_error_name(rc));
}

void lbe_transport_release(struct lbe_transport *t) {
	if (!t || !t->interface_claimed) return;
	libusb_release_interface(t->handle, 0);
	t->interface_claimed = 0;
}

int lbe_transport_read_input(struct lbe_transport *t, uint8_t ep,
                              uint8_t *buf, size_t len, int timeout_ms) {
	/* Same overrun concern as feat_set/feat_get: libusb's WinUSB backend
	 * can write past `length` into the user buffer on an interrupt-IN
	 * transfer. MSVC /GS catches it (STATUS_STACK_BUFFER_OVERRUN). Even a
	 * 64-byte local matching the Mini's wMaxPacketSize=64 isn't enough,
	 * so stage into an oversized buffer and truncate to `len` on copy-out. */
	uint8_t xfer[LBE_WIN_RX_STAGE] = {0};
	int ask = (int)(len > sizeof xfer ? sizeof xfer : len);
	int transferred = 0;
	int rc = libusb_interrupt_transfer(t->handle, ep, xfer, ask,
	                                    &transferred, timeout_ms);
	if (rc == LIBUSB_ERROR_TIMEOUT) return 0;
	if (rc < 0)
		return lbe_fail(LBE_E_IO, "reading from the device failed: %s",
		                libusb_error_name(rc));
	if ((size_t)transferred > len) transferred = (int)len;
	memcpy(buf, xfer, (size_t)transferred);
	return transferred;
}

#endif
