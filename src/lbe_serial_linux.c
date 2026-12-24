/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2024-2026 Benjamin Vernoux
 */
#ifdef __linux__

#include "lbe_serial.h"
#include "lbe_common.h"
#include "lbe_error.h"
#include "lbe_linux.h"
#include "lbe_platform.h"

#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <unistd.h>
#include <termios.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

struct lbe_serial {
	int  fd;
	char rx[1024];
	int  rx_len;
};

struct lbe_serial *lbe_serial_open(const char *path, int *err) {
	int fd = open(path, O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (fd < 0) {
		*err = errno == EACCES
			? lbe_fail(LBE_E_ACCESS, "no permission to open %s. Install "
			           "contrib/70-lbe-142x.rules or add yourself to the "
			           "dialout group (see README, GNU/Linux permissions)", path)
			: lbe_fail(LBE_E_IO, "open %s: %s", path, strerror(errno));
		return NULL;
	}

	struct termios t;
	if (tcgetattr(fd, &t) < 0) {
		*err = lbe_fail(LBE_E_IO, "%s is not a serial port: %s", path,
		                strerror(errno));
		close(fd);
		return NULL;
	}
	cfmakeraw(&t);
	cfsetispeed(&t, B9600);
	cfsetospeed(&t, B9600);
	t.c_cflag |= CLOCAL | CREAD;
	t.c_cc[VMIN]  = 0;
	t.c_cc[VTIME] = 0;
	tcsetattr(fd, TCSANOW, &t);
	tcflush(fd, TCIFLUSH);

	struct lbe_serial *s = calloc(1, sizeof *s);
	if (!s) {
		close(fd);
		*err = lbe_fail(LBE_E_IO, "out of memory");
		return NULL;
	}
	s->fd = fd;
	return s;
}

void lbe_serial_close(struct lbe_serial *s) {
	if (!s) return;
	if (s->fd >= 0) close(s->fd);
	free(s);
}

int lbe_serial_get_dcd(struct lbe_serial *s) {
	if (!s) return -1;
	int status = 0;
	if (ioctl(s->fd, TIOCMGET, &status) < 0) return -1;
	return (status & TIOCM_CAR) ? 1 : 0;
}

int lbe_serial_readline(struct lbe_serial *s, char *buf, size_t n,
                        int timeout_ms) {
	if (!s || !buf || n < 2) return -1;
	uint32_t start = lbe_millis();
	while (1) {
		char *nl = memchr(s->rx, '\n', (size_t)s->rx_len);
		if (nl) {
			size_t line_len = (size_t)(nl - s->rx);
			if (line_len && s->rx[line_len - 1] == '\r') line_len--;
			if (line_len > n - 1) line_len = n - 1;
			memcpy(buf, s->rx, line_len);
			buf[line_len] = '\0';
			int consumed = (int)(nl - s->rx) + 1;
			memmove(s->rx, s->rx + consumed,
			        (size_t)(s->rx_len - consumed));
			s->rx_len -= consumed;
			return (int)line_len;
		}
		long left = (long)timeout_ms - (long)(lbe_millis() - start);
		if (left <= 0) return 0;

		struct timeval tv = { left / 1000, (left % 1000) * 1000 };
		fd_set rfds;
		FD_ZERO(&rfds);
		FD_SET(s->fd, &rfds);
		int rc = select(s->fd + 1, &rfds, NULL, NULL, &tv);
		if (rc < 0) {
			if (errno == EINTR) continue;
			return lbe_fail(LBE_E_IO, "serial port: %s", strerror(errno));
		}
		if (rc == 0) return 0;

		if (s->rx_len >= (int)sizeof s->rx - 1) s->rx_len = 0;
		ssize_t got = read(s->fd, s->rx + s->rx_len,
		                   (size_t)(sizeof s->rx - (size_t)s->rx_len));
		if (got < 0 && errno == EINTR) continue;
		/* Readable but empty means hung up: the device was unplugged. */
		if (got <= 0)
			return lbe_fail(LBE_E_IO, "serial port: %s",
			                got < 0 ? strerror(errno) : "device disconnected");
		s->rx_len += (int)got;
	}
}

static int read_line(const char *path, char *out, size_t n) {
	FILE *f = fopen(path, "r");
	if (!f) return -1;
	int ok = fgets(out, (int)n, f) != NULL;
	fclose(f);
	if (!ok) return -1;
	out[strcspn(out, "\r\n")] = '\0';
	return 0;
}

/* The CDC port belongs to the same USB device as the HID interface, so sysfs
 * tells which ttyACM it is without opening ports of other devices. */
int lbe_linux_find_tty(const char *sys, const char *dev, uint16_t vid,
                       uint16_t pid, const char *serial, char *out, size_t n) {
	char path[PATH_MAX], value[128];
	snprintf(path, sizeof path, "%s/class/tty", sys);
	DIR *dir = opendir(path);
	int found = -1;
	struct dirent *ent;
	while (dir && found < 0 && (ent = readdir(dir)) != NULL) {
		if (strncmp(ent->d_name, "ttyACM", 6) != 0) continue;
		/* tty device -> USB interface; the USB device is one level up. */
		snprintf(path, sizeof path, "%s/class/tty/%s/device/../idVendor",
		         sys, ent->d_name);
		if (read_line(path, value, sizeof value) < 0 ||
		    strtoul(value, NULL, 16) != vid) continue;
		snprintf(path, sizeof path, "%s/class/tty/%s/device/../idProduct",
		         sys, ent->d_name);
		if (read_line(path, value, sizeof value) < 0 ||
		    strtoul(value, NULL, 16) != pid) continue;
		if (serial && serial[0]) {
			snprintf(path, sizeof path, "%s/class/tty/%s/device/../serial",
			         sys, ent->d_name);
			if (read_line(path, value, sizeof value) == 0 &&
			    strcmp(value, serial) != 0) continue;
		}
		if (snprintf(out, n, "%s/%s", dev, ent->d_name) < (int)n) found = 0;
	}
	if (dir) closedir(dir);
	return found;
}

int lbe_serial_find(const struct lbe_usb_info *info, char *out, size_t n) {
	if (lbe_linux_find_tty("/sys", "/dev", VID_LBE, info->pid, info->serial,
	                       out, n) == 0) return LBE_OK;
	return lbe_fail(LBE_E_NOT_FOUND, "the device has no serial port with GPS "
	                "data. If you know it, use --port /dev/ttyACM0");
}

#endif
