/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2024-2026 Benjamin Vernoux
 */
#ifdef __linux__

#include "lbe_transport.h"
#include "lbe_error.h"
#include "lbe_linux.h"

#include <linux/hidraw.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <dirent.h>
#include <limits.h>
#include <errno.h>

#ifndef HIDIOCSFEATURE
#define HIDIOCSFEATURE(len)    _IOC(_IOC_WRITE|_IOC_READ, 'H', 0x06, len)
#define HIDIOCGFEATURE(len)    _IOC(_IOC_WRITE|_IOC_READ, 'H', 0x07, len)
#endif

/* The first HIDIOCxFEATURE ioctls right after opening /dev/hidrawN can
 * race with the kernel HID stack / device firmware finishing their
 * post-enumerate handshake and return -EPIPE (USB control-pipe STALL),
 * -EAGAIN, or -EBUSY. The Windows transport already handles this via
 * ctrl_transfer_retry(); mirror the same 3-try / 20 ms backoff here.
 * Repeating a command is safe: each one sets an absolute value. */
#define LBE_CTRL_RETRY_MAX      3
#define LBE_CTRL_RETRY_SLEEP_US 20000

static int ioctl_retry(int fd, unsigned long req, void *arg) {
	int rc = -1;
	for (int attempt = 0; attempt < LBE_CTRL_RETRY_MAX; attempt++) {
		rc = ioctl(fd, req, arg);
		if (rc >= 0) return rc;
		if (errno != EPIPE && errno != EAGAIN && errno != EBUSY
		    && errno != EINTR) break;
		/* Skip the backoff on the last iteration: it would be wasted
		 * wall-clock, and if usleep got interrupted by a signal it
		 * would clobber errno before the caller's strerror sees it. */
		if (attempt + 1 < LBE_CTRL_RETRY_MAX)
			usleep(LBE_CTRL_RETRY_SLEEP_US);
	}
	return rc;
}

struct lbe_transport {
	int fd;
};

/* First line of a small sysfs file, "" if it cannot be read. */
static void read_attr(const char *path, char *out, size_t n) {
	out[0] = '\0';
	FILE *f = fopen(path, "r");
	if (!f) return;
	if (!fgets(out, (int)n, f)) out[0] = '\0';
	fclose(f);
	out[strcspn(out, "\r\n")] = '\0';
}

/* USB strings end up on terminals and in JSON: printable ASCII only. */
static void copy_clean(char *out, size_t n, const char *s) {
	size_t i = 0;
	for (; s[i] && s[i] != '\n' && i + 1 < n; i++)
		out[i] = (s[i] >= 0x20 && s[i] < 0x7F) ? s[i] : '?';
	out[i] = '\0';
}

/* Read HID_ID / HID_NAME / HID_UNIQ from the uevent file of a hidraw node.
 * Returns 0 if it is a USB device of `vid` with a PID from the list. */
static int read_uevent(const char *path, uint16_t vid, const uint16_t *pids,
                       struct lbe_usb_info *info) {
	FILE *f = fopen(path, "r");
	if (!f) return -1;
	char line[256];
	unsigned bus = 0, v = 0, p = 0;
	while (fgets(line, sizeof line, f)) {
		if (strncmp(line, "HID_ID=", 7) == 0) {
			if (sscanf(line + 7, "%x:%x:%x", &bus, &v, &p) != 3) v = 0;
		} else if (strncmp(line, "HID_NAME=", 9) == 0) {
			copy_clean(info->product, sizeof info->product, line + 9);
		} else if (strncmp(line, "HID_UNIQ=", 9) == 0) {
			copy_clean(info->serial, sizeof info->serial, line + 9);
		}
	}
	fclose(f);
	if (bus != 0x0003 || v != vid) return -1;
	for (; *pids; pids++) {
		if (p == *pids) { info->pid = *pids; return 0; }
	}
	return -1;
}

static int by_path(const void *a, const void *b) {
	const struct lbe_usb_info *x = a, *y = b;
	size_t lx = strlen(x->path), ly = strlen(y->path);
	if (lx != ly) return lx < ly ? -1 : 1;  /* hidraw2 before hidraw10 */
	return strcmp(x->path, y->path);
}

/* Identify devices from sysfs, so that no foreign hidraw node is opened and
 * a clock without permissions is still found. The roots are parameters for
 * the tests. */
int lbe_linux_scan(const char *sys, const char *dev, uint16_t vid,
                   const uint16_t *pids, struct lbe_usb_info *out, int max) {
	char path[PATH_MAX];
	snprintf(path, sizeof path, "%s/class/hidraw", sys);
	DIR *dir = opendir(path);
	if (!dir) return 0;  /* no hidraw device at all */

	int n = 0;
	struct dirent *ent;
	while (n < max && (ent = readdir(dir)) != NULL) {
		if (strncmp(ent->d_name, "hidraw", 6) != 0) continue;
		struct lbe_usb_info info;
		memset(&info, 0, sizeof info);
		snprintf(path, sizeof path, "%s/class/hidraw/%s/device/uevent",
		         sys, ent->d_name);
		if (read_uevent(path, vid, pids, &info) < 0) continue;

		/* device -> HID device; above it the interface, then the USB
		 * device with its descriptors. */
		char bcd[16];
		snprintf(path, sizeof path, "%s/class/hidraw/%s/device/../../bcdDevice",
		         sys, ent->d_name);
		read_attr(path, bcd, sizeof bcd);
		info.bcd_device = (uint16_t)strtoul(bcd, NULL, 16);

		if (snprintf(info.path, sizeof info.path, "%s/%s", dev,
		             ent->d_name) >= (int)sizeof info.path) continue;
		info.accessible = access(info.path, R_OK | W_OK) == 0;
		out[n++] = info;
	}
	closedir(dir);
	qsort(out, (size_t)n, sizeof *out, by_path);
	return n;
}

int lbe_transport_list(uint16_t vid, const uint16_t *pids,
                       struct lbe_usb_info *out, int max) {
	return lbe_linux_scan("/sys", "/dev", vid, pids, out, max);
}

struct lbe_transport *lbe_transport_open(uint16_t vid,
                                          const struct lbe_usb_info *info,
                                          int *err) {
	int fd = open(info->path, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		if (errno == EACCES || errno == EPERM)
			*err = lbe_fail(LBE_E_ACCESS, "no permission to open %s. Install "
			        "contrib/70-lbe-142x.rules into /etc/udev/rules.d and "
			        "replug the device (see README, GNU/Linux permissions)", info->path);
		else
			*err = lbe_fail(LBE_E_IO, "open %s: %s", info->path, strerror(errno));
		return NULL;
	}

	/* hidraw numbers are reused: make sure this is still the same model. */
	struct hidraw_devinfo raw;
	if (ioctl(fd, HIDIOCGRAWINFO, &raw) < 0 ||
	    (uint16_t)raw.vendor != vid || (uint16_t)raw.product != info->pid) {
		close(fd);
		*err = lbe_fail(LBE_E_NOT_FOUND, "%s is no longer the selected device",
		                info->path);
		return NULL;
	}

	struct lbe_transport *t = calloc(1, sizeof *t);
	if (!t) {
		close(fd);
		*err = lbe_fail(LBE_E_IO, "out of memory");
		return NULL;
	}
	t->fd = fd;
	return t;
}

void lbe_transport_close(struct lbe_transport *t) {
	if (!t) return;
	close(t->fd);
	free(t);
}

/* hidraw uses buf[0] as the Report ID signal: when it's 0 the kernel
 * treats the report as having no ID and skips the first byte of the
 * buffer on both SET and GET (the USB wire then carries exactly
 * LBE_REPORT_SIZE bytes starting from buf[1]). When non-zero, the
 * kernel sends/receives the buffer verbatim. We always work with a
 * (LBE_REPORT_SIZE+1)-byte scratch and copy into/out of the caller's
 * LBE_REPORT_SIZE-byte data area to hide this asymmetry. */
int lbe_transport_feat_set(struct lbe_transport *t, uint8_t report_id,
                            const uint8_t *data) {
	uint8_t buf[LBE_REPORT_SIZE + 1] = {0};
	if (report_id == 0) {
		buf[0] = 0;
		memcpy(&buf[1], data, LBE_REPORT_SIZE);
		if (ioctl_retry(t->fd, HIDIOCSFEATURE(LBE_REPORT_SIZE + 1), buf) < 0)
			return lbe_fail(LBE_E_IO, "sending command 0x%02X failed: %s",
			                data[0], strerror(errno));
	} else {
		memcpy(buf, data, LBE_REPORT_SIZE);
		buf[0] = report_id; /* kernel derives wValue from buf[0] */
		if (ioctl_retry(t->fd, HIDIOCSFEATURE(LBE_REPORT_SIZE), buf) < 0)
			return lbe_fail(LBE_E_IO, "sending command 0x%02X failed: %s",
			                data[0], strerror(errno));
	}
	return 0;
}

int lbe_transport_feat_get(struct lbe_transport *t, uint8_t report_id,
                            uint8_t *data) {
	uint8_t buf[LBE_REPORT_SIZE + 1] = {0};
	size_t len = report_id ? LBE_REPORT_SIZE : LBE_REPORT_SIZE + 1;
	buf[0] = report_id;
	int got = ioctl_retry(t->fd, HIDIOCGFEATURE(len), buf);
	if (got < 0)
		return lbe_fail(LBE_E_IO, "reading the settings failed: %s",
		                strerror(errno));
	if (got < LBE_REPORT_MIN)
		return lbe_fail(LBE_E_IO, "the device sent a short settings report "
		                "(%d bytes)", got);
	memcpy(data, report_id ? buf : &buf[1], LBE_REPORT_SIZE);
	return 0;
}

int lbe_transport_claim(struct lbe_transport *t) { (void)t; return 0; }
void lbe_transport_release(struct lbe_transport *t) { (void)t; }

int lbe_transport_read_input(struct lbe_transport *t, uint8_t ep,
                              uint8_t *buf, size_t len, int timeout_ms) {
	(void)ep; /* hidraw reads from whatever IN endpoint the HID stack
	           * associated with the device; ep is only meaningful on
	           * libusb. */
	struct timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
	fd_set rfds;
	FD_ZERO(&rfds);
	FD_SET(t->fd, &rfds);
	int rc = select(t->fd + 1, &rfds, NULL, NULL, &tv);
	if (rc < 0)
		return errno == EINTR ? 0 :
		       lbe_fail(LBE_E_IO, "waiting for data failed: %s", strerror(errno));
	if (rc == 0) return 0;
	ssize_t got = read(t->fd, buf, len);
	if (got < 0)
		return lbe_fail(LBE_E_IO, "reading from the device failed: %s",
		                strerror(errno));
	return (int)got;
}

#endif
