/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 lbe-142x contributors
 *
 * Simulated USB transport for the tests. $LBE_SIM_DIR contains a file
 * "devices" with one line per clock:
 *
 *     NAME PID(hex) BCD(hex) SERIAL|- ACCESSIBLE(0|1)
 *
 * and for every clock:
 *     NAME.report  its settings report, 60 bytes
 *     NAME.frames  interrupt-IN frames of 64 bytes, played back in order (optional)
 *     NAME.faults  words that make it misbehave (optional): fail_get, fail_set,
 *                  ignore_set, swap_outputs
 *     NAME.log     written here: one line "ID DATA" in hex per command received
 *
 * The clock is implemented from docs/protocol.md, not from the model code.
 */
#include "lbe_transport.h"
#include "lbe_error.h"
#include "lbe_platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct lbe_transport {
	char     name[64];
	uint16_t pid;
	uint8_t  report[LBE_REPORT_SIZE];
	long     frame_pos;
	int      fail_get, fail_set, ignore_set, swap_outputs;
};

static FILE *sim_open(const char *name, const char *suffix, const char *mode) {
	char dir[512], path[700];
	if (!lbe_getenv("LBE_SIM_DIR", dir, sizeof dir)) return NULL;
	snprintf(path, sizeof path, "%s/%s%s", dir, name, suffix);
	return fopen(path, mode);
}

int lbe_transport_list(uint16_t vid, const uint16_t *pids,
                       struct lbe_usb_info *out, int max) {
	(void)vid;
	FILE *f = sim_open("devices", "", "r");
	if (!f) return 0;
	char line[256];
	int n = 0;
	while (n < max && fgets(line, sizeof line, f)) {
		struct lbe_usb_info info;
		char name[64], serial[64];
		unsigned pid, bcd;
		memset(&info, 0, sizeof info);
		if (sscanf(line, "%63s %x %x %63s %d", name, &pid, &bcd, serial,
		           &info.accessible) != 5) continue;
		const uint16_t *p = pids;
		while (*p && *p != pid) p++;
		if (!*p) continue;
		info.pid = (uint16_t)pid;
		info.bcd_device = (uint16_t)bcd;
		snprintf(info.path, sizeof info.path, "sim:%s", name);
		if (strcmp(serial, "-") != 0)
			snprintf(info.serial, sizeof info.serial, "%s", serial);
		snprintf(info.product, sizeof info.product, "Simulated \"clock\"");
		out[n++] = info;
	}
	fclose(f);
	return n;
}

struct lbe_transport *lbe_transport_open(uint16_t vid,
                                          const struct lbe_usb_info *info,
                                          int *err) {
	(void)vid;
	if (!info->accessible) {
		*err = lbe_fail(LBE_E_ACCESS, "no permission to open %s", info->path);
		return NULL;
	}
	struct lbe_transport *t = calloc(1, sizeof *t);
	if (!t) { *err = lbe_fail(LBE_E_IO, "out of memory"); return NULL; }
	snprintf(t->name, sizeof t->name, "%s", info->path + strlen("sim:"));
	t->pid = info->pid;

	FILE *f = sim_open(t->name, ".report", "rb");
	size_t got = f ? fread(t->report, 1, sizeof t->report, f) : 0;
	if (f) fclose(f);
	if (got != sizeof t->report) {
		*err = lbe_fail(LBE_E_IO, "%s has no report file", info->path);
		free(t);
		return NULL;
	}
	if ((f = sim_open(t->name, ".faults", "r")) != NULL) {
		char word[32];
		while (fscanf(f, "%31s", word) == 1) {
			if (strcmp(word, "fail_get") == 0)     t->fail_get = 1;
			if (strcmp(word, "fail_set") == 0)     t->fail_set = 1;
			if (strcmp(word, "ignore_set") == 0)   t->ignore_set = 1;
			if (strcmp(word, "swap_outputs") == 0) t->swap_outputs = 1;
		}
		fclose(f);
	}
	return t;
}

void lbe_transport_close(struct lbe_transport *t) { free(t); }

static void set_bit(uint8_t *b, int bit, int on) {
	*b = (uint8_t)(on ? (*b | (1 << bit)) : (*b & ~(1 << bit)));
}

static void command_1420(uint8_t *r, const uint8_t *d) {
	switch (d[0]) {
	case 0x03: case 0x04: memcpy(&r[6], &d[1], 4); break;
	case 0x07: r[10] = d[1]; break;
	case 0x0B: r[18] = d[1]; break;
	default: break;  /* 0x01: not visible in the report */
	}
}

static void command_1421(uint8_t *r, const uint8_t *d, int swap) {
	switch (d[0]) {
	case 0x01:
		set_bit(&r[1], swap ? 6 : 5, d[1] & 0x02);
		set_bit(&r[1], swap ? 5 : 6, d[1] & 0x01);
		break;
	case 0x05: case 0x06: memcpy(&r[6],  &d[5], 4); break;
	case 0x09: case 0x0A: memcpy(&r[14], &d[5], 4); break;
	case 0x0B: r[18] = d[1]; break;
	case 0x0C: set_bit(&r[1], 7, d[1]); break;
	case 0x0D: r[19] = d[1]; break;
	case 0x0E: r[20] = d[1]; break;
	default: break;
	}
}

static void command_mini(uint8_t *r, const uint8_t *d) {
	switch (d[0]) {
	case 0x01: r[0] = d[1]; break;
	case 0x03: r[1] = d[1]; break;
	case 0x04: memcpy(&r[2], &d[1], 19); break;
	default: break;
	}
}

int lbe_transport_feat_set(struct lbe_transport *t, uint8_t report_id,
                            const uint8_t *data) {
	FILE *f = sim_open(t->name, ".log", "a");
	if (f) {
		fprintf(f, "%02x ", report_id);
		for (int i = 0; i < LBE_REPORT_SIZE; i++) fprintf(f, "%02x", data[i]);
		fprintf(f, "\n");
		fclose(f);
	}
	/* The 142x take the opcode as report ID, the Mini has no report IDs. */
	if (report_id != (t->pid == 0x2211 ? 0 : data[0]))
		return lbe_fail(LBE_E_IO, "simulated clock: wrong report ID");
	if (t->fail_set && !(t->pid == 0x2211 && (data[0] == 0x08 || data[0] == 0x0A)))
		return lbe_fail(LBE_E_IO, "sending command 0x%02X failed: simulated", data[0]);
	if (t->ignore_set) return LBE_OK;

	if (t->pid == 0x2443)      command_1420(t->report, data);
	else if (t->pid == 0x2211) command_mini(t->report, data);
	else                       command_1421(t->report, data, t->swap_outputs);

	if ((f = sim_open(t->name, ".report", "wb")) != NULL) {
		fwrite(t->report, 1, sizeof t->report, f);
		fclose(f);
	}
	return LBE_OK;
}

int lbe_transport_feat_get(struct lbe_transport *t, uint8_t report_id,
                            uint8_t *data) {
	if (t->fail_get || report_id != (t->pid == 0x2211 ? 0 : 0x4B))
		return lbe_fail(LBE_E_IO, "reading the settings failed: simulated");
	memcpy(data, t->report, LBE_REPORT_SIZE);
	return LBE_OK;
}

int lbe_transport_claim(struct lbe_transport *t) { (void)t; return 0; }
void lbe_transport_release(struct lbe_transport *t) { (void)t; }

int lbe_transport_read_input(struct lbe_transport *t, uint8_t ep,
                              uint8_t *buf, size_t len, int timeout_ms) {
	(void)ep;
	uint8_t frame[64];
	size_t got = 0;
	FILE *f = sim_open(t->name, ".frames", "rb");
	if (f) {
		if (fseek(f, t->frame_pos * 64, SEEK_SET) == 0)
			got = fread(frame, 1, sizeof frame, f);
		fclose(f);
	}
	if (got != sizeof frame) {
		lbe_sleep_ms(timeout_ms);
		return 0;
	}
	t->frame_pos++;
	memcpy(buf, frame, len < sizeof frame ? len : sizeof frame);
	return (int)(len < sizeof frame ? len : sizeof frame);
}
