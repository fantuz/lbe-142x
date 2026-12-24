/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2024-2026 Benjamin Vernoux
 */
#include "lbe_platform.h"

#include "lbe_error.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

void lbe_sleep_ms(int ms) {
	if (ms <= 0) return;
#ifdef _WIN32
	Sleep((DWORD)ms);
#else
	usleep((useconds_t)ms * 1000);
#endif
}

uint32_t lbe_millis(void) {
#ifdef _WIN32
	return (uint32_t)GetTickCount();
#else
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)(ts.tv_sec * 1000u + (uint32_t)(ts.tv_nsec / 1000000));
#endif
}

int lbe_getenv(const char *name, char *out, size_t n) {
	if (!name || !out || n == 0) return 0;
	out[0] = '\0';

	const char *v;
#if defined(_MSC_VER)
	char   *buf = NULL;
	size_t  buf_len = 0;
	if (_dupenv_s(&buf, &buf_len, name) != 0 || !buf) return 0;
	v = buf;
#else
	v = getenv(name);
#endif

	int ok = 0;
	if (v && v[0]) {
		size_t copy = strlen(v);
		if (copy > n - 1) copy = n - 1;
		memcpy(out, v, copy);
		out[copy] = '\0';
		ok = 1;
	}
#if defined(_MSC_VER)
	free(buf);
#endif
	return ok;
}

void lbe_utc_now(char *out, size_t n) {
	time_t now = time(NULL);
	struct tm tm;
#ifdef _WIN32
	if (gmtime_s(&tm, &now) != 0) memset(&tm, 0, sizeof tm);
#else
	if (!gmtime_r(&now, &tm)) memset(&tm, 0, sizeof tm);
#endif
	if (strftime(out, n, "%Y-%m-%dT%H:%M:%SZ", &tm) == 0 && n) out[0] = '\0';
}

static int replace_file(const char *from, const char *to) {
#ifdef _WIN32
	return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING |
	                             MOVEFILE_WRITE_THROUGH) ? 0 : -1;
#else
	return rename(from, to);
#endif
}

static int flush_to_disk(FILE *f) {
	if (fflush(f) != 0) return -1;
#ifdef _WIN32
	return _commit(_fileno(f));
#else
	return fsync(fileno(f));
#endif
}

int lbe_write_file(const char *path, const char *data, size_t len) {
	size_t n = strlen(path) + sizeof ".tmp";
	char *tmp = malloc(n);
	if (!tmp) return lbe_fail(LBE_E_FILE, "out of memory");
	snprintf(tmp, n, "%s.tmp", path);

	int ok = 0;
	FILE *f = fopen(tmp, "wb");
	if (f) {
		ok = fwrite(data, 1, len, f) == len && flush_to_disk(f) == 0;
		if (fclose(f) != 0) ok = 0;
		if (ok) ok = replace_file(tmp, path) == 0;
		if (!ok) remove(tmp);
	}
	free(tmp);
	return ok ? LBE_OK : lbe_fail(LBE_E_FILE, "cannot write %s", path);
}

void lbe_enable_vt(void) {
#ifdef _WIN32
	HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
	DWORD mode;
	if (h != INVALID_HANDLE_VALUE && GetConsoleMode(h, &mode)) {
		SetConsoleMode(h, mode | 0x0004 /* ENABLE_VIRTUAL_TERMINAL_PROCESSING */);
	}
#endif
}
