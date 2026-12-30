/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2024-2026 Benjamin Vernoux
 */
#ifdef _WIN32

#include "lbe_serial.h"
#include "lbe_error.h"
#include "lbe_platform.h"

#include "lbe_common.h"
#include "lbe_windows.h"

#include <windows.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* GUID_DEVCLASS_PORTS: serial and printer ports. */
static const GUID CLASS_PORTS =
	{ 0x4d36e978, 0xe325, 0x11ce, { 0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18 } };

struct lbe_serial {
	HANDLE h;
	char   rx[1024];
	int    rx_len;
};

struct lbe_serial *lbe_serial_open(const char *path, int *err) {
	/* COM1..COM9 work bare; COM10+ must use the \\.\ namespace. Just
	 * always prefix it; both forms accept \\.\COMx. */
	char full[64];
	_snprintf_s(full, sizeof full, _TRUNCATE, "\\\\.\\%s", path);

	HANDLE h = CreateFileA(full, GENERIC_READ | GENERIC_WRITE, 0, NULL,
	                        OPEN_EXISTING, 0, NULL);
	if (h == INVALID_HANDLE_VALUE) {
		DWORD e = GetLastError();
		*err = lbe_fail(e == ERROR_ACCESS_DENIED ? LBE_E_ACCESS : LBE_E_IO,
		                "cannot open %s: %s", path,
		                e == ERROR_ACCESS_DENIED ? "used by another program" :
		                e == ERROR_FILE_NOT_FOUND ? "no such port" : "system error");
		return NULL;
	}

	DCB dcb;
	memset(&dcb, 0, sizeof dcb);
	dcb.DCBlength = sizeof dcb;
	if (!GetCommState(h, &dcb)) {
		*err = lbe_fail(LBE_E_IO, "%s: GetCommState failed", path);
		CloseHandle(h);
		return NULL;
	}
	dcb.BaudRate     = CBR_9600;
	dcb.ByteSize     = 8;
	dcb.Parity       = NOPARITY;
	dcb.StopBits     = ONESTOPBIT;
	dcb.fBinary      = TRUE;
	dcb.fAbortOnError = FALSE;
	if (!SetCommState(h, &dcb)) {
		*err = lbe_fail(LBE_E_IO, "%s: SetCommState failed", path);
		CloseHandle(h);
		return NULL;
	}

	COMMTIMEOUTS to;
	memset(&to, 0, sizeof to);
	/* Block the read up to 100 ms total; return as soon as any byte
	 * arrives. Avoid the MAXDWORD non-blocking special case which on
	 * some drivers returns 0 bytes forever when nothing is queued. */
	to.ReadIntervalTimeout        = 50;
	to.ReadTotalTimeoutConstant   = 100;
	to.ReadTotalTimeoutMultiplier = 0;
	SetCommTimeouts(h, &to);

	/* Drain any stale buffered bytes and raise DTR/RTS so the CDC
	 * device starts transmitting (some firmwares gate NMEA on DTR). */
	PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR);
	EscapeCommFunction(h, SETDTR);
	EscapeCommFunction(h, SETRTS);

	struct lbe_serial *s = calloc(1, sizeof *s);
	if (!s) {
		CloseHandle(h);
		*err = lbe_fail(LBE_E_IO, "out of memory");
		return NULL;
	}
	s->h = h;
	return s;
}

void lbe_serial_close(struct lbe_serial *s) {
	if (!s) return;
	if (s->h && s->h != INVALID_HANDLE_VALUE) CloseHandle(s->h);
	free(s);
}

int lbe_serial_get_dcd(struct lbe_serial *s) {
	if (!s) return -1;
	DWORD ms = 0;
	if (!GetCommModemStatus(s->h, &ms)) return -1;
	return (ms & MS_RLSD_ON) ? 1 : 0;
}

int lbe_serial_readline(struct lbe_serial *s, char *buf, size_t n,
                        int timeout_ms) {
	if (!s || !buf || n < 2) return -1;
	DWORD start = GetTickCount();
	while (1) {
		/* Is there a line already in the buffer? */
		char *nl = (char *)memchr(s->rx, '\n', (size_t)s->rx_len);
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
		if (GetTickCount() - start >= (DWORD)timeout_ms) return 0;

		if (s->rx_len >= (int)sizeof s->rx - 1) s->rx_len = 0;
		DWORD got = 0;
		BOOL ok = ReadFile(s->h, s->rx + s->rx_len,
		                   (DWORD)(sizeof s->rx - (size_t)s->rx_len),
		                   &got, NULL);
		if (!ok) return lbe_fail(LBE_E_IO, "serial port: device disconnected");
		if (got > 0) s->rx_len += (int)got;
	}
}

/* The port of this device, or none: no other port is opened. A COM port is one
 * interface of the USB device, whose ID with the serial number is the parent's. */
int lbe_serial_find(const struct lbe_usb_info *info, char *out, size_t n) {
	char dbg_buf[2];
	int debug = lbe_getenv("LBE_NMEA_DEBUG", dbg_buf, sizeof dbg_buf);
	char likely[32] = "";
	int  likely_n = 0, sure = 0;

	HDEVINFO set = SetupDiGetClassDevsA(&CLASS_PORTS, NULL, NULL, DIGCF_PRESENT);
	if (set == INVALID_HANDLE_VALUE)
		return lbe_fail(LBE_E_IO, "cannot list the serial ports: system error %lu",
		                GetLastError());
	SP_DEVINFO_DATA dev;
	dev.cbSize = sizeof dev;
	for (DWORD i = 0; !sure && SetupDiEnumDeviceInfo(set, i, &dev); i++) {
		char id[MAX_DEVICE_ID_LEN] = "", name[32] = "";
		DEVINST parent;
		int match = LBE_PORT_OTHER;
		if (CM_Get_Device_IDA(dev.DevInst, id, sizeof id, 0) == CR_SUCCESS)
			match = lbe_windows_match_id(id, VID_LBE, info->pid, info->serial);
		if (match != LBE_PORT_SURE &&
		    CM_Get_Parent(&parent, dev.DevInst, 0) == CR_SUCCESS &&
		    CM_Get_Device_IDA(parent, id, sizeof id, 0) == CR_SUCCESS)
			match = lbe_windows_match_id(id, VID_LBE, info->pid, info->serial);
		if (debug) fprintf(stderr, "port %lu: %s (%d)\n", i, id, match);
		if (match == LBE_PORT_OTHER) continue;

		HKEY key = SetupDiOpenDevRegKey(set, &dev, DICS_FLAG_GLOBAL, 0,
		                                DIREG_DEV, KEY_READ);
		if (key == INVALID_HANDLE_VALUE) continue;
		DWORD len = sizeof name - 1, type = 0;
		LONG rc = RegQueryValueExA(key, "PortName", NULL, &type, (BYTE *)name, &len);
		RegCloseKey(key);
		if (rc != ERROR_SUCCESS || type != REG_SZ || strncmp(name, "COM", 3) != 0)
			continue;
		_snprintf_s(likely, sizeof likely, _TRUNCATE, "%s", name);
		likely_n++;
		sure = match == LBE_PORT_SURE;
	}
	SetupDiDestroyDeviceInfoList(set);
	if (sure || likely_n == 1) {
		_snprintf_s(out, n, _TRUNCATE, "%s", likely);
		return LBE_OK;
	}
	return lbe_fail(LBE_E_NOT_FOUND, likely_n
	                ? "several clocks have a serial port, and Windows gives no serial "
	                  "number for them. Name it with --port COM12"
	                : "the device has no serial port with GPS data. If you know it, "
	                  "use --port COM12");
}

#endif
