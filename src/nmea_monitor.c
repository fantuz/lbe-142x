/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2024-2026 Benjamin Vernoux
 */
#include "nmea_monitor.h"
#include "lbe_serial.h"
#include "lbe_platform.h"
#include "nmea.h"
#include "gnss_view.h"

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Live chronometer-style NMEA + 1PPS monitor. The 1421 streams GPS
 * data over USB CDC (not HID) and drives the u-blox 1PPS onto the
 * CDC DCD line. Port selection: --port first, else lbe_serial_find().
 *
 * Design: read NMEA with a short timeout (20 ms) so we poll DCD at
 * ~50 Hz. Redraw at ~20 Hz, interpolating sub-second UTC from
 * (now - last_edge). A ring of recent intervals feeds jitter stats. */
#define PPS_HISTORY     30
#define REDRAW_PERIOD   50   /* ms between screen redraws (~20 Hz) */
#define READ_TIMEOUT    20   /* ms; caps DCD poll period */

struct pps_tracker {
	int      dcd_prev;
	uint32_t edge_ms;           /* lbe_millis of last rising edge */
	uint32_t edges;
	uint32_t hist[PPS_HISTORY]; /* recent intervals in ms, circular */
	uint32_t hist_n;            /* total intervals pushed (>= edges-1) */
	uint32_t last_nmea_ms;      /* last NMEA arrival (for NMEA->edge latency) */
	uint32_t nmea_to_edge_ms;   /* latency of most recent edge */
};

static void pps_on_edge(struct pps_tracker *p, uint32_t now) {
	if (p->edges > 0) {
		p->hist[p->hist_n % PPS_HISTORY] = now - p->edge_ms;
		p->hist_n++;
	}
	if (p->last_nmea_ms) p->nmea_to_edge_ms = now - p->last_nmea_ms;
	p->edge_ms = now;
	p->edges++;
}

static struct gnss_pps pps_stats(const struct pps_tracker *p) {
	struct gnss_pps out = { .edges = p->edges, .nmea_to_edge_ms = p->nmea_to_edge_ms };
	uint32_t n = p->hist_n < PPS_HISTORY ? p->hist_n : PPS_HISTORY;
	if (n == 0) return out;
	uint32_t mn = UINT32_MAX, mx = 0, sum = 0;
	for (uint32_t i = 0; i < n; i++) {
		uint32_t v = p->hist[i];
		if (v < mn) mn = v;
		if (v > mx) mx = v;
		sum += v;
	}
	out.samples = n;
	out.avg_ms = sum / n;
	out.min_ms = mn;
	out.max_ms = mx;
	return out;
}

static void draw_screen(const char *title, const char *port,
                        const struct gnss_pvt *pvt, const struct gnss_svinfo *sv,
                        const struct pps_tracker *pps, int lines, int bad_ck,
                        uint32_t now, int hide_position) {
	int frac_ms = -1;
	if (pps->edges > 0) {
		uint32_t f = now - pps->edge_ms;
		if (f > 999) f = 999;  /* cap if PPS stalls */
		frac_ms = (int)f;
	}
	gnss_draw(title, pvt, sv, frac_ms, hide_position);

	if (pps->edges == 0) {
		printf("\nPPS:    waiting for DCD edge...\033[K\n");
	} else {
		struct gnss_pps p = pps_stats(pps);
		if (p.samples == 0) {
			printf("\nPPS:    edges=%" PRIu32 "  waiting for interval samples..."
			       "\033[K\n", pps->edges);
		} else {
			printf("\nPPS:    edges=%" PRIu32 "  avg=%" PRIu32 " ms  "
			       "min=%" PRIu32 "  max=%" PRIu32 "  (last %" PRIu32
			       ")  NMEA->edge=%" PRIu32 " ms\033[K\n",
			       p.edges, p.avg_ms, p.min_ms, p.max_ms, p.samples,
			       p.nmea_to_edge_ms);
		}
	}
	printf("Stream: lines=%d bad_ck=%d  port=%s\033[K\n\033[J",
	       lines, bad_ck, port);
	fflush(stdout);
}

int nmea_monitor(struct lbe_transport *t, const struct lbe_usb_info *info,
                 const struct lbe_monitor_opts *opts) {
	(void)t;
	char port[128];
	if (opts->port) {
		snprintf(port, sizeof port, "%s", opts->port);
	} else {
		int rc = lbe_serial_find(info, port, sizeof port);
		if (rc < 0) return rc;
	}

	int rc = LBE_OK;
	struct lbe_serial *s = lbe_serial_open(port, &rc);
	if (!s) return rc;

	struct gnss_pvt pvt = {0};
	struct gnss_svinfo sv = {0};
	struct nmea_state st;
	nmea_state_init(&st);
	struct pps_tracker pps = {0};
	pps.dcd_prev = lbe_serial_get_dcd(s);

	char title[64];
	snprintf(title, sizeof title, "%s GPS Monitor", lbe_model_by_pid(info->pid)->name);
	if (!opts->json) {
		lbe_enable_vt();
		printf("\033[2J\033[H");
		printf("Opening %s and waiting for NMEA...\n", port);
		fflush(stdout);
	}

	char dbg_buf[2];
	int debug = lbe_getenv("LBE_NMEA_DEBUG", dbg_buf, sizeof dbg_buf);

	int lines = 0;
	int bad_ck = 0;
	int pending = 0;    /* sentences since the last finished update */
	unsigned updates = 0;
	uint32_t last_redraw = 0;
	uint32_t last_data = lbe_millis();

	while (!opts->count || updates < opts->count) {
		int dcd = lbe_serial_get_dcd(s);
		if (dcd >= 0 && pps.dcd_prev == 0 && dcd == 1) {
			pps_on_edge(&pps, lbe_millis());
		}
		if (dcd >= 0) pps.dcd_prev = dcd;

		char line[256];
		int r = lbe_serial_readline(s, line, sizeof line, READ_TIMEOUT);
		if (r < 0) { rc = r; break; }
		uint32_t now = lbe_millis();
		if (r > 0) {
			lines++;
			pps.last_nmea_ms = now;
			if (debug) fprintf(stderr, "%s\n", line);
			const char *star = strchr(line, '*');
			if (star && !nmea_checksum_ok(line)) {
				bad_ck++;
			} else if (line[0] == '$') {
				/* Receivers start every epoch with RMC: the update
				 * before it is complete. */
				if (strlen(line) > 6 && strncmp(line + 3, "RMC", 3) == 0 && pending) {
					if (opts->json) {
						struct gnss_pps p = pps_stats(&pps);
						/* A port without the DCD line has no 1PPS to tell of. */
						gnss_json(&pvt, &sv, pps.dcd_prev < 0 ? NULL : &p,
						          opts->hide_position);
					}
					pending = 0;
					updates++;
				}
				if (nmea_feed(&st, line, &pvt, &sv)) pending++;
				last_data = now;
			}
		} else if ((opts->json || opts->count) &&
		           now - last_data > LBE_MONITOR_TIMEOUT_MS) {
			rc = lbe_fail(LBE_E_TIMEOUT, "no NMEA data on %s for %d s",
			              port, LBE_MONITOR_TIMEOUT_MS / 1000);
			break;
		}

		if (opts->json || now - last_redraw < REDRAW_PERIOD) continue;
		last_redraw = now;
		draw_screen(title, port, &pvt, &sv, &pps, lines, bad_ck, now,
		            opts->hide_position);
	}

	lbe_serial_close(s);
	return rc;
}
