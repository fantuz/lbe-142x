/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2024-2026 Benjamin Vernoux
 */
#include "lbe_common.h"
#include "lbe_model.h"
#include "lbe_transport.h"
#include "lbe_platform.h"
#include "gnss_view.h"
#include "nmea_monitor.h"
#include "si5328.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MINI_INPUT_REPORT_SIZE 64
#define MINI_INTERRUPT_IN_EP   0x81

/* Mini has no Report ID in its HID descriptor -- every command uses
 * wValue=0x0300 and places the opcode in data[0]. */
static int mini_cmd(struct lbe_transport *t, uint8_t op,
                    const uint8_t *args, size_t n) {
	uint8_t buf[LBE_REPORT_SIZE] = {0};
	buf[0] = op;
	if (args && n) {
		size_t room = LBE_REPORT_SIZE - 1;
		memcpy(&buf[1], args, n > room ? room : n);
	}
	return lbe_transport_feat_set(t, 0, buf);
}

/* Vendor bootstrap so the interrupt-IN endpoint streams NAV-PVT.
 * Captured from the Windows vendor tool's pcap, with NAV-SAT (01 35)
 * substituted for the legacy NAV-SVINFO (01 30). The u-blox 8 in this
 * Mini reports PROTVER 18.00, which supports NAV-SAT; it carries the
 * gnssId per SV and a richer quality/used flag word. */
static void mini_enable_gps_stream(struct lbe_transport *t) {
	static const uint8_t sat[]    = {0x06, 0x01, 0x08, 0x00, 0x01, 0x35, 0x14};
	static const uint8_t clock_[] = {0x06, 0x01, 0x08, 0x00, 0x01, 0x22, 0x14};
	static const uint8_t pvt[]    = {0x06, 0x01, 0x08, 0x00, 0x01, 0x07, 0x0A};
	static const uint8_t refresh  = 0x04;
	uint8_t drain[LBE_REPORT_SIZE];

	mini_cmd(t, LBE_MINI_NAV_STREAM, &refresh, 1);
	(void)lbe_transport_feat_get(t, 0, drain);
	(void)lbe_transport_feat_get(t, 0, drain);
	mini_cmd(t, LBE_MINI_UBX_WRAP, sat,    sizeof sat);
	mini_cmd(t, LBE_MINI_UBX_WRAP, clock_, sizeof clock_);
	mini_cmd(t, LBE_MINI_UBX_WRAP, pvt,    sizeof pvt);
}

/* Forward declaration -- defined below, next to mini_monitor, but also
 * used by mini_sample_nav (called from mini_get_status). */
static void mini_sample_nav(struct lbe_transport *t, struct lbe_status *s);

static int mini_init(struct lbe_transport *t) {
	/* Neither is needed for the settings themselves; what does need the
	 * stream reports it as missing. */
	(void)lbe_transport_claim(t);
	mini_enable_gps_stream(t);
	return LBE_OK;
}

static int mini_get_status(struct lbe_transport *t, struct lbe_status *s,
                           int want_lock) {
	uint8_t f[LBE_REPORT_SIZE];
	int rc = lbe_transport_feat_get(t, 0, f);
	if (rc < 0) return rc;

	/* Feature report, verified against the vendor v1.17 UI:
	 *   f[0]       outputs enable (0=off, non-zero=on; vendor writes 3)
	 *   f[1]       drive strength forward index: 0=8mA, 1=16mA,
	 *              2=24mA, 3=32mA (= Si5328 register field)
	 *   f[2..4]    fin, 3-byte LE
	 *   f[5..7]    N3-1
	 *   f[8]       N2_HS-4
	 *   f[9..11]   N2_LS-1
	 *   f[12]      N1_HS-4
	 *   f[13..15]  NC1_LS-1
	 *   f[20]      BW */
	struct si5328_plan p = {
		.fin    = lbe_u24(&f[2]),
		.n3     = lbe_u24(&f[5]) + 1u,
		.n2_hs  = (uint32_t)f[8] + 4u,
		.n2_ls  = lbe_u24(&f[9]) + 1u,
		.n1_hs  = (uint32_t)f[12] + 4u,
		.nc1_ls = lbe_u24(&f[13]) + 1u,
	};
	s->frequency[0]   = si5328_fout(&p, &s->frequency_exact);
	s->out_enabled[0] = f[0] != 0;
	s->drive_ma       = ((f[1] & 0x03) + 1) * 8;

	/* The Mini has no status byte in this report; the same bits as on the
	 * other models are put together here for the display. */
	if (f[0] != 0) s->raw_status |= LBE_OUT1_EN_BIT;
	if (!want_lock) return LBE_OK;

	mini_sample_nav(t, s);
	if (s->pll_locked == 1) s->raw_status |= LBE_PLL_LOCK_BIT;
	if (s->gps_locked == 1) s->raw_status |= LBE_GPS_LOCK_BIT;
	return LBE_OK;
}

static int mini_check_frequency(uint32_t hz) {
	struct si5328_plan p;
	if (si5328_solve(hz, &p) == 0) return LBE_OK;
	uint32_t near_hz = si5328_nearest(hz, 1000);
	if (near_hz)
		return lbe_fail(LBE_E_PARAM, "the LBE-Mini cannot generate exactly "
		                "%u Hz, the nearest it can is %u Hz", hz, near_hz);
	return lbe_fail(LBE_E_PARAM, "the LBE-Mini cannot generate exactly %u Hz", hz);
}

static void put_u24(uint8_t *p, uint32_t v) {
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
}

static int mini_set_frequency(struct lbe_transport *t, int output, uint32_t hz) {
	(void)output;
	struct si5328_plan plan;
	if (si5328_solve(hz, &plan) < 0) return mini_check_frequency(hz);
	/* Opcode 0x04 payload (19 bytes):
	 *   [0..2]   fin (3-byte LE)
	 *   [3..5]   N3-1
	 *   [6]      N2_HS-4
	 *   [7..9]   N2_LS-1
	 *   [10]     N1_HS-4
	 *   [11..13] NC1_LS-1
	 *   [14..16] NC2_LS-1 (= NC1_LS on the single-output Mini)
	 *   [17]     SKEW
	 *   [18]     BW */
	uint8_t p[19] = {0};
	put_u24(&p[0],  plan.fin);
	put_u24(&p[3],  plan.n3 - 1);
	p[6]  = (uint8_t)(plan.n2_hs - 4);
	put_u24(&p[7],  plan.n2_ls - 1);
	p[10] = (uint8_t)(plan.n1_hs - 4);
	put_u24(&p[11], plan.nc1_ls - 1);
	put_u24(&p[14], plan.nc1_ls - 1);
	p[17] = 0;
	p[18] = 9;
	return mini_cmd(t, LBE_MINI_SET_PLL, p, sizeof p);
}

static int mini_set_outputs(struct lbe_transport *t, int out1, int out2) {
	(void)out2;
	uint8_t arg = out1 ? 0x03 : 0x00;
	return mini_cmd(t, LBE_142X_EN_OUT, &arg, 1);
}

static int mini_blink_leds(struct lbe_transport *t) {
	/* Vendor GUI semantics (v1.17, USBPcap-confirmed):
	 *   0x02 0x01 -> start LED blinking (latched, continues until stop)
	 *   0x02 0x00 -> stop LED blinking
	 * The GUI's button is a toggle. For the CLI we emulate the advertised
	 * "3 seconds" behaviour: start, wait, stop. */
	uint8_t on  = 0x01;
	uint8_t off = 0x00;
	int rc = mini_cmd(t, LBE_142X_BLINK_OUT, &on, 1);
	if (rc < 0) return rc;
	lbe_sleep_ms(3000);
	return mini_cmd(t, LBE_142X_BLINK_OUT, &off, 1);
}

/* UBX NAV-PVT (class 01, id 07) and NAV-SAT (class 01, id 35) decode
 * as the Mini streams them out of the interrupt-IN endpoint. The stream
 * was enabled in mini_init. Redraw a full screen each time we get a fresh
 * NAV-PVT; keep the most recent NAV-SAT alongside. Shared PVT/SVinfo
 * types come from gnss_view.h so the 1421 NMEA path can feed the same
 * renderer. */

static void mini_parse_pvt(const uint8_t *p, int n, struct gnss_pvt *pvt) {
	if (n < 92) return;
	pvt->year     = (uint16_t)(p[4] | (p[5] << 8));
	pvt->month    = p[6];
	pvt->day      = p[7];
	pvt->hour     = p[8];
	pvt->min      = p[9];
	pvt->sec      = p[10];
	pvt->fix_type = p[20];
	pvt->num_sv   = p[23];
	pvt->lon_1e7  = (int32_t)((uint32_t)p[24] | ((uint32_t)p[25] << 8)
	                        | ((uint32_t)p[26] << 16) | ((uint32_t)p[27] << 24));
	pvt->lat_1e7  = (int32_t)((uint32_t)p[28] | ((uint32_t)p[29] << 8)
	                        | ((uint32_t)p[30] << 16) | ((uint32_t)p[31] << 24));
	pvt->hmsl_mm  = (int32_t)((uint32_t)p[36] | ((uint32_t)p[37] << 8)
	                        | ((uint32_t)p[38] << 16) | ((uint32_t)p[39] << 24));
	pvt->has_pos  = p[20] >= 2 && (p[21] & 0x01);  /* flags: gnssFixOK */
	pvt->valid = 1;
}

/* NAV-SAT payload (UBX PROTVER 18+):
 *   p[0..3]  iTOW (u32 LE)
 *   p[4]     version (0x01)
 *   p[5]     numSvs
 *   p[6..7]  reserved
 *   p[8+12*i .. 8+12*i+11] per-SV block:
 *     s[0]    gnssId (0=GPS 1=SBAS 2=Gal 3=BDS 4=IMES 5=QZSS 6=GLO 7=NavIC)
 *     s[1]    svId
 *     s[2]    cno (dB-Hz)
 *     s[3]    elev (i8, deg)
 *     s[4..5] azim (i16 LE, deg)
 *     s[6..7] prRes (i16 LE, m*0.1)
 *     s[8..11] flags (u32 LE): bit 3 = svUsed (used in nav solution) */
static void mini_parse_sat(const uint8_t *p, int n, struct gnss_svinfo *sv) {
	if (n < 8) return;
	uint8_t num = p[5];
	if ((int)(8 + num * 12) > n) num = (uint8_t)((n - 8) / 12);
	if (num > 64) num = 64;
	sv->num_ch = num;
	for (uint8_t i = 0; i < num; i++) {
		const uint8_t *s = &p[8 + i * 12];
		uint32_t flags = (uint32_t)s[8]
		              | ((uint32_t)s[9]  << 8)
		              | ((uint32_t)s[10] << 16)
		              | ((uint32_t)s[11] << 24);
		sv->sats[i].gnss_id = s[0];
		sv->sats[i].svid    = s[1];
		sv->sats[i].cno     = s[2];
		sv->sats[i].elev    = (int8_t)s[3];
		sv->sats[i].azim    = (int16_t)((uint16_t)s[4] | ((uint16_t)s[5] << 8));
		sv->sats[i].used    = (uint8_t)((flags >> 3) & 0x01u);
	}
	sv->valid = 1;
}

/* UBX Fletcher-8 checksum over class/id/length/payload. */
static int mini_ubx_ck_ok(const uint8_t *msg, size_t total) {
	if (total < 8) return 0;
	uint8_t ca = 0, cb = 0;
	for (size_t k = 2; k < total - 2; k++) {
		ca = (uint8_t)(ca + msg[k]);
		cb = (uint8_t)(cb + ca);
	}
	return ca == msg[total-2] && cb == msg[total-1];
}

/* Reassembly of the UBX byte stream from the interrupt-IN frames, whose
 * layout is described at mini_sample_nav(). Only r[2..got-1] of frames with
 * bit 7 of r[1] set belong to the stream. We rely on 0xB5 0x62 sync +
 * length + Fletcher-8 checksum to cleanly recover messages and skip
 * padding / stale bytes. Returns the number of NAV-PVT updates applied so
 * the caller can trigger a redraw. */
struct mini_ubx_stats {
	uint32_t frames_total;
	uint32_t frames_ubx;   /* r[1] bit 7 set -- frame carries UBX bytes */
	uint32_t frames_ka;    /* bit 7 clear -- keepalive / padding, skipped */
	uint32_t parsed;       /* UBX messages passed checksum and dispatched */
	uint32_t ck_fails;     /* Fletcher-8 mismatches */
	uint32_t resyncs;      /* non-padding garbage bytes scanned past */
	uint32_t pad_skips;    /* 0x00 / 0xFF inter-message padding scanned past */
	uint32_t buf_resets;   /* reassembly buffer overflow resets */
};

/* A NAV-SAT message with 72 satellites takes 880 bytes. */
#define MINI_UBX_BUF     2048
#define MINI_UBX_MAX_LEN 1024

static int mini_consume_ubx(uint8_t *buf, size_t *buf_len, size_t buf_cap,
                            const uint8_t *frame, int got,
                            struct gnss_pvt *pvt, struct gnss_svinfo *sv,
                            struct mini_ubx_stats *st) {
	if (got < 2) return 0;
	if (st) st->frames_total++;
	/* Bit 7 of the status byte marks UBX-data frames. Keepalive /
	 * padding frames have bit 7 clear and r[2..] is 0xFF/0x00 filler --
	 * appending them to the reassembly buffer corrupts messages that
	 * span two UBX frames. Skip them entirely. */
	if ((frame[1] & 0x80) == 0) {
		if (st) st->frames_ka++;
		return 0;
	}
	if (st) st->frames_ubx++;
	if (got < 3) return 0;

	size_t payload = (size_t)(got - 2);
	if (*buf_len + payload > buf_cap) {
		*buf_len = 0;
		if (st) st->buf_resets++;
	}
	memcpy(buf + *buf_len, frame + 2, payload);
	*buf_len += payload;

	int pvt_updates = 0;
	size_t i = 0;
	while (i + 8 <= *buf_len) {
		if (buf[i] != 0xB5 || buf[i+1] != 0x62) {
			if (st) {
				if (buf[i] == 0x00 || buf[i] == 0xFF) st->pad_skips++;
				else                                  st->resyncs++;
			}
			i++;
			continue;
		}
		uint16_t ubx_len = (uint16_t)(buf[i+4] | (buf[i+5] << 8));
		if (ubx_len > MINI_UBX_MAX_LEN) {
			i++;
			if (st) st->resyncs++;
			continue;
		}
		size_t total = (size_t)8 + ubx_len;
		if (i + total > *buf_len) break;

		if (!mini_ubx_ck_ok(&buf[i], total)) {
			i++;
			if (st) { st->ck_fails++; st->resyncs++; }
			continue;
		}

		uint8_t class_ = buf[i+2];
		uint8_t id     = buf[i+3];
		const uint8_t *p = &buf[i+6];

		if (class_ == 0x01 && id == 0x07) {
			mini_parse_pvt(p, ubx_len, pvt);
			if (pvt->valid) pvt_updates++;
		} else if (class_ == 0x01 && id == 0x35) {
			mini_parse_sat(p, ubx_len, sv);
		}
		if (st) st->parsed++;
		i += total;
	}
	if (i > 0) {
		memmove(buf, buf + i, *buf_len - i);
		*buf_len -= i;
	}
	return pvt_updates;
}

/* Sample up to ~3 s of interrupt-IN frames for the PLL and GPS state and
 * the signal loss count. If the device sends nothing they stay unknown.
 *
 * Interrupt-IN frame layout (libusb view, 64 bytes) -- reverse-engineered
 * from `mini GPS clock configuration.exe` (VB6) at 0x00415cad (signal
 * loss), 0x00415d25 (GPS bit), 0x00415e45 (PLL bit). The VB6 code reads
 * its HID buffer at offsets +1 and +2, where buffer[0] is the implicit
 * Report ID 0 prepended by the Windows HID stack. Stripping that prefix
 * maps buffer[1+N] -> our r[N]:
 *
 *   r[0]    : signal loss count (u8, displayed as "Signal loss count: N")
 *   r[1]    : status bitmap
 *             bit 0 (0x01) set  => "No GPS signal"  (red)
 *             bit 1 (0x02) set  => "No PLL lock"    (red)
 *             bit 7 (0x80) set  => this frame carries UBX stream bytes
 *                                  in r[2..]; 0 = keepalive / padding
 *   r[2..63]: UBX byte stream when (r[1] & 0x80), else padding (0xFF/0x00)
 *
 * The PLL/GPS bits in r[1] are valid on every frame, independent of bit
 * 7 -- we sample them unconditionally. */
static void mini_sample_nav(struct lbe_transport *t, struct lbe_status *s) {
	struct gnss_pvt pvt = {0};
	struct gnss_svinfo sv = {0};
	uint8_t buf[MINI_UBX_BUF];
	size_t buf_len = 0;

	for (int i = 0; i < 60; i++) {
		uint8_t r[MINI_INPUT_REPORT_SIZE];
		int got = lbe_transport_read_input(t, MINI_INTERRUPT_IN_EP,
		                                    r, sizeof r, 50);
		if (got < 0) break;
		if (got < 2) continue;
		s->signal_loss_count = r[0];
		s->pll_locked = !(r[1] & 0x02);
		s->gps_locked = !(r[1] & 0x01);
		mini_consume_ubx(buf, &buf_len, sizeof buf, r, got, &pvt, &sv, NULL);
	}
	/* "GPS Lock" falls back to UBX NAV-PVT fixType >= 2 when the status
	 * byte reports no signal. */
	if (s->gps_locked == 0 && pvt.valid && pvt.fix_type >= 2) s->gps_locked = 1;
}

static int mini_monitor(struct lbe_transport *t, const struct lbe_usb_info *info,
                        const struct lbe_monitor_opts *opts) {
	(void)info;
	struct gnss_pvt    pvt = {0};
	struct gnss_svinfo sv  = {0};
	struct mini_ubx_stats stats = {0};
	uint8_t buf[MINI_UBX_BUF];
	size_t buf_len = 0;
	unsigned shown = 0;
	uint32_t last_data = lbe_millis();
	int unattended = opts->json || opts->count;

	if (!opts->json) {
		lbe_enable_vt();
		printf("\033[2J\033[H");
		printf("Waiting for GPS stream...\n");
		fflush(stdout);
	}

	while (!opts->count || shown < opts->count) {
		uint8_t r[MINI_INPUT_REPORT_SIZE];
		int got = lbe_transport_read_input(t, MINI_INTERRUPT_IN_EP,
		                                    r, sizeof r, 500);
		if (got < 0) return got;
		int updates = got == 0 ? 0 :
			mini_consume_ubx(buf, &buf_len, sizeof buf, r, got,
			                 &pvt, &sv, &stats);
		if (updates <= 0) {
			if (unattended && lbe_millis() - last_data > LBE_MONITOR_TIMEOUT_MS)
				return lbe_fail(LBE_E_TIMEOUT, "no GPS data from the device "
				                "for %d s", LBE_MONITOR_TIMEOUT_MS / 1000);
			continue;
		}
		last_data = lbe_millis();
		shown++;
		if (opts->json) {
			gnss_json(&pvt, &sv, NULL, opts->hide_position);
			continue;
		}
		gnss_draw("LBE-Mini GPS Monitor", &pvt, &sv, -1, opts->hide_position);
		printf("\nStream: frames=%u ubx=%u ka=%u msgs=%u "
		       "ck_fail=%u resync=%u pad=%u ovf=%u\033[K\n\033[J",
		       stats.frames_total, stats.frames_ubx, stats.frames_ka,
		       stats.parsed, stats.ck_fails, stats.resyncs,
		       stats.pad_skips, stats.buf_resets);
		fflush(stdout);
	}
	return LBE_OK;
}

/* Send UBX-MON-VER poll (class 0x0A, id 0x04, no payload) through the
 * Mini's UBX wrapper opcode, then read the response from the interrupt-IN
 * stream. The firmware adds the B5 62 sync + checksum itself, so we only
 * hand it {class, id, len_lo, len_hi}. Response layout:
 *   [0..29]   swVersion (30 bytes, null-padded ASCII)
 *   [30..39]  hwVersion (10 bytes, null-padded ASCII)
 *   [40..]    zero-or-more 30-byte extension strings
 * Typical u-blox 7/M8 modules append extensions listing PROTVER, GPS/GLO/
 * BDS/GAL constellations enabled, AID/AOP flags, etc. */
static int mini_gps_info(struct lbe_transport *t, struct lbe_gps_info *info) {
	static const uint8_t mon_ver_poll[] = {0x0A, 0x04, 0x00, 0x00};
	int rc = mini_cmd(t, LBE_MINI_UBX_WRAP, mon_ver_poll, sizeof mon_ver_poll);
	if (rc < 0) return rc;

	uint8_t buf[MINI_UBX_BUF];
	size_t buf_len = 0;
	for (int iter = 0; iter < 200; iter++) {
		uint8_t r[MINI_INPUT_REPORT_SIZE];
		int got = lbe_transport_read_input(t, MINI_INTERRUPT_IN_EP,
		                                    r, sizeof r, 50);
		if (got < 0) return got;
		/* Keepalive frames would tear the answer apart, as in
		 * mini_consume_ubx(). */
		if (got < 3 || !(r[1] & 0x80)) continue;
		size_t payload = (size_t)(got - 2);
		if (buf_len + payload > sizeof buf) buf_len = 0;
		memcpy(buf + buf_len, r + 2, payload);
		buf_len += payload;

		size_t i = 0;
		while (i + 8 <= buf_len) {
			if (buf[i] != 0xB5 || buf[i+1] != 0x62) { i++; continue; }
			uint16_t ulen = (uint16_t)(buf[i+4] | (buf[i+5] << 8));
			if (ulen > MINI_UBX_MAX_LEN) { i++; continue; }
			size_t total = (size_t)8 + ulen;
			if (i + total > buf_len) break;
			if (!mini_ubx_ck_ok(&buf[i], total)) { i++; continue; }

			if (buf[i+2] == 0x0A && buf[i+3] == 0x04 && ulen >= 40) {
				const uint8_t *p = &buf[i+6];
				memcpy(info->sw_version, p, 30);
				memcpy(info->hw_version, p + 30, 10);
				for (size_t off = 40; off + 30 <= ulen &&
				     info->extension_count < 32; off += 30)
					memcpy(info->extensions[info->extension_count++],
					       p + off, 30);
				return LBE_OK;
			}
			i += total;
		}
		if (i > 0) {
			memmove(buf, buf + i, buf_len - i);
			buf_len -= i;
		}
	}
	return lbe_fail(LBE_E_TIMEOUT, "no answer from the GPS module");
}

static int mini_set_drive_ma(struct lbe_transport *t, unsigned ma) {
	if (ma != 8 && ma != 16 && ma != 24 && ma != 32)
		return lbe_fail(LBE_E_PARAM, "invalid drive strength %u mA "
		                "(allowed: 8, 16, 24, 32)", ma);
	/* Forward index: 0=8mA ... 3=32mA (= Si5328 CLK_x DRV field). */
	uint8_t arg = (uint8_t)((ma / 8u) - 1u);
	return mini_cmd(t, LBE_MINI_SET_DRIVE, &arg, 1);
}

const struct lbe_model_ops lbe_ops_mini = {
	.name               = "LBE-Mini",
	.min_freq           = LBE_MINI_MIN_FREQ,
	.max_freq           = LBE_MINI_MAX_FREQ,
	.outputs            = 1,
	.init               = mini_init,
	.check_frequency    = mini_check_frequency,
	.get_status         = mini_get_status,
	.set_frequency      = mini_set_frequency,
	.set_outputs        = mini_set_outputs,
	.blink_leds         = mini_blink_leds,
	.set_drive_ma       = mini_set_drive_ma,
	.monitor            = mini_monitor,
	.gps_info           = mini_gps_info,
};
