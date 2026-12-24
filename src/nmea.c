/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2024-2026 Benjamin Vernoux
 */
#include "nmea.h"

#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

void nmea_state_init(struct nmea_state *s) {
	memset(s, 0, sizeof *s);
}

int nmea_checksum_ok(const char *line) {
	if (!line || line[0] != '$') return 0;
	uint8_t ck = 0;
	const char *p = line + 1;
	while (*p && *p != '*') { ck ^= (uint8_t)*p; p++; }
	if (*p != '*' || !p[1] || !p[2]) return 0;
	char hex[3] = {p[1], p[2], 0};
	unsigned expected = (unsigned)strtoul(hex, NULL, 16);
	return expected == ck;
}

/* Split a NMEA body on commas into up to max_fields pointers. Returns
 * the number of fields. Modifies `buf` in place (inserts NULs). The
 * leading `$` and trailing `*CS` are expected to already be stripped. */
static int split_fields(char *buf, char **fields, int max_fields) {
	int n = 0;
	char *p = buf;
	fields[n++] = p;
	while (*p && n < max_fields) {
		if (*p == ',') {
			*p = '\0';
			fields[n++] = p + 1;
		}
		p++;
	}
	return n;
}

static uint8_t talker_to_gnss_id(const char *talker) {
	if (talker[0] == 'G' && talker[1] == 'P') return 0;  /* GPS */
	if (talker[0] == 'G' && talker[1] == 'L') return 6;  /* GLONASS */
	if (talker[0] == 'G' && talker[1] == 'A') return 2;  /* Galileo */
	if (talker[0] == 'G' && talker[1] == 'B') return 3;  /* BeiDou */
	if (talker[0] == 'B' && talker[1] == 'D') return 3;  /* BeiDou alt */
	if (talker[0] == 'G' && talker[1] == 'Q') return 5;  /* QZSS */
	if (talker[0] == 'G' && talker[1] == 'N') return 0;  /* mixed GNSS -> default to GPS bin */
	return 0;
}

/* Parse NMEA lat/lon: "DDMM.MMMM" + hemisphere -> int32_t * 1e7. */
static int32_t parse_lat_lon(const char *raw, const char *hemi) {
	if (!raw || !raw[0]) return 0;
	double val = atof(raw);
	double degs = (int)(val / 100);
	double mins = val - degs * 100;
	double result = degs + mins / 60.0;
	if (hemi && (hemi[0] == 'S' || hemi[0] == 'W')) result = -result;
	return (int32_t)(result * 1.0e7);
}

/* Parse hhmmss(.sss) time into hour/min/sec. */
static void parse_utc(const char *raw, uint8_t *h, uint8_t *m, uint8_t *s) {
	if (!raw || strlen(raw) < 6) return;
	char buf[3] = {0};
	buf[0] = raw[0]; buf[1] = raw[1]; *h = (uint8_t)atoi(buf);
	buf[0] = raw[2]; buf[1] = raw[3]; *m = (uint8_t)atoi(buf);
	buf[0] = raw[4]; buf[1] = raw[5]; *s = (uint8_t)atoi(buf);
}

/* Parse ddmmyy date. */
static void parse_date(const char *raw, uint16_t *y, uint8_t *mo, uint8_t *d) {
	if (!raw || strlen(raw) < 6) return;
	char buf[3] = {0};
	buf[0] = raw[0]; buf[1] = raw[1]; *d  = (uint8_t)atoi(buf);
	buf[0] = raw[2]; buf[1] = raw[3]; *mo = (uint8_t)atoi(buf);
	buf[0] = raw[4]; buf[1] = raw[5]; *y  = (uint16_t)(2000 + atoi(buf));
}

static int handle_gga(const struct nmea_state *s, char **f, int nf,
                      struct gnss_pvt *pvt) {
	if (nf < 10) return 0;
	parse_utc(f[1], &pvt->hour, &pvt->min, &pvt->sec);
	pvt->lat_1e7 = parse_lat_lon(f[2], f[3]);
	pvt->lon_1e7 = parse_lat_lon(f[4], f[5]);
	/* GGA only tells fix or no fix; 2D / 3D comes from GSA. */
	int fix = atoi(f[6]) > 0;
	if (!fix)                      pvt->fix_type = 0;
	else if (!s->gsa_seen || pvt->fix_type < 2) pvt->fix_type = 3;
	pvt->has_pos  = fix && f[2][0] && f[4][0];
	pvt->num_sv   = (uint8_t)atoi(f[7]);
	pvt->hmsl_mm  = (int32_t)(atof(f[9]) * 1000.0);
	pvt->valid    = 1;
	return NMEA_GOT_PVT;
}

static int handle_rmc(char **f, int nf, struct gnss_pvt *pvt) {
	if (nf < 10) return 0;
	parse_utc(f[1], &pvt->hour, &pvt->min, &pvt->sec);
	if (f[2][0] == 'V') {  /* void/invalid fix: do not keep showing the old one */
		parse_date(f[9], &pvt->year, &pvt->month, &pvt->day);
		pvt->has_pos  = 0;
		pvt->fix_type = 0;
		return NMEA_GOT_PVT;
	}
	pvt->lat_1e7 = parse_lat_lon(f[3], f[4]);
	pvt->lon_1e7 = parse_lat_lon(f[5], f[6]);
	parse_date(f[9], &pvt->year, &pvt->month, &pvt->day);
	pvt->valid = 1;
	return NMEA_GOT_PVT;
}

/* Remove all SVs with this gnss_id from the working buffer. */
static void purge_gnss(struct nmea_state *s, uint8_t gnss_id) {
	uint8_t w = 0;
	for (uint8_t i = 0; i < s->work_count; i++) {
		if (s->work[i].gnss_id != gnss_id) {
			if (w != i) s->work[w] = s->work[i];
			w++;
		}
	}
	s->work_count = w;
}

/* NMEA numbers SBAS satellites 33..64 (as GPS) and GLONASS 65..96. */
static uint8_t gnss_from_prn(uint8_t gnss_id, int prn) {
	if (gnss_id == 0 && prn >= 33 && prn <= 64)   return 1;
	if (gnss_id == 0 && prn >= 65 && prn <= 96)   return 6;
	if (gnss_id == 0 && prn >= 193 && prn <= 202) return 5;
	return gnss_id;
}

static void mark_used(const struct nmea_state *s, struct gnss_sv *sats, uint8_t n) {
	for (uint8_t i = 0; i < n; i++) {
		uint8_t g = sats[i].gnss_id, id = sats[i].svid;
		sats[i].used = g < 8 ? (uint8_t)((s->used[g][id >> 3] >> (id & 7)) & 1) : 0;
	}
}

static int handle_gsa(struct nmea_state *s, const char *talker, char **f, int nf,
                      struct gnss_pvt *pvt, struct gnss_svinfo *sv) {
	/* $xxGSA,A,3,<PRN1>,<PRN2>,...,<PRN12>,<PDOP>,<HDOP>,<VDOP>[,<system>]*CS
	 * Fields 3..14 are the PRNs currently used in the fix. A receiver using
	 * several constellations sends one GSA each: with talker GN, and from
	 * NMEA 4.1 on with the system ID in the last field. */
	static const uint8_t system_id[] = {0, 0, 6, 2, 3, 5};
	if (nf < 15) return 0;

	uint8_t gnss_id = talker_to_gnss_id(talker);
	int known = strncmp(talker, "GN", 2) != 0;
	if (nf > 18 && f[18][0]) {
		int sys = atoi(f[18]);
		if (sys >= 1 && sys < (int)sizeof system_id) {
			gnss_id = system_id[sys];
			known = 1;
		}
	}

	int fix = atoi(f[2]);
	if (fix >= 1 && fix <= 3) {
		s->gsa_seen = 1;
		pvt->fix_type = (uint8_t)(fix == 1 ? 0 : fix);
	}

	uint8_t cleared = 0;
	if (known) {  /* also when no satellite of this system is in use */
		memset(s->used[gnss_id], 0, sizeof s->used[gnss_id]);
		cleared = (uint8_t)(1u << gnss_id);
	}
	for (int i = 0; i < 12; i++) {
		int prn = atoi(f[3 + i]);
		if (prn < 1 || prn > 255) continue;
		uint8_t g = gnss_from_prn(gnss_id, prn);
		if (!(cleared & (1u << g))) {
			memset(s->used[g], 0, sizeof s->used[g]);
			cleared = (uint8_t)(cleared | (1u << g));
		}
		s->used[g][prn >> 3] = (uint8_t)(s->used[g][prn >> 3] | (1u << (prn & 7)));
	}
	if (fix == 1) memset(s->used, 0, sizeof s->used);
	mark_used(s, sv->sats, sv->num_ch);
	return NMEA_GOT_SV;
}

static int handle_gsv(struct nmea_state *s, const char *talker,
                      char **f, int nf, struct gnss_svinfo *sv) {
	if (nf < 4) return 0;
	uint8_t gnss_id = talker_to_gnss_id(talker);
	if (gnss_id > 7) return 0;

	int total_msgs = atoi(f[1]);
	int msg_num    = atoi(f[2]);
	/* int sv_count   = atoi(f[3]); */

	if (msg_num == 1) {
		purge_gnss(s, gnss_id);
		s->expect_msg[gnss_id] = 1;
	}
	if (msg_num != s->expect_msg[gnss_id]) {
		/* out of order; reset and wait for next msg 1 */
		s->expect_msg[gnss_id] = 0;
		return 0;
	}
	s->expect_msg[gnss_id] = (uint8_t)(msg_num + 1);

	for (int i = 0; i < 4; i++) {
		int base = 4 + i * 4;
		if (base + 3 >= nf) break;
		if (!f[base][0]) continue;  /* blank SV slot */
		if (s->work_count >= 64) break;
		struct gnss_sv *e = &s->work[s->work_count++];
		e->svid    = (uint8_t)atoi(f[base]);
		e->gnss_id = gnss_id;
		e->elev    = (int8_t)atoi(f[base + 1]);
		e->azim    = (int16_t)atoi(f[base + 2]);
		e->cno     = (uint8_t)atoi(f[base + 3]);
		e->used    = 0;  /* set from the last GSA below */
	}

	if (msg_num == total_msgs) {
		/* Commit working buffer to output. */
		for (uint8_t i = 0; i < s->work_count; i++) {
			sv->sats[i] = s->work[i];
			sv->sats[i].gnss_id = gnss_from_prn(s->work[i].gnss_id, s->work[i].svid);
		}
		mark_used(s, sv->sats, s->work_count);
		sv->num_ch = s->work_count;
		sv->valid  = 1;
		return NMEA_GOT_SV;
	}
	return 0;
}

int nmea_feed(struct nmea_state *s, const char *line,
              struct gnss_pvt *pvt, struct gnss_svinfo *sv) {
	if (!line || line[0] != '$') return 0;
	/* Tolerate missing/wrong checksum — u-blox streams are well-formed
	 * but cheap USB-CDC bridges sometimes drop the `*CS` on boundary
	 * frames. Skip only if we can see a `*` but it's wrong. */
	const char *star = strchr(line, '*');
	if (star && !nmea_checksum_ok(line)) return 0;

	char body[256];
	/* strip leading '$' and trailing `*CS` */
	size_t len = strlen(line + 1);
	if (star) len = (size_t)(star - (line + 1));
	if (len >= sizeof body) return 0;
	memcpy(body, line + 1, len);
	body[len] = '\0';

	char *fields[32];
	int nf = split_fields(body, fields, 32);
	if (nf < 1 || strlen(fields[0]) < 5) return 0;

	const char *sentence = fields[0] + 2;  /* skip talker ID */
	const char *talker   = fields[0];      /* "GP", "GN", "GL", ... */

	if (strcmp(sentence, "GGA") == 0) return handle_gga(s, fields, nf, pvt);
	if (strcmp(sentence, "RMC") == 0) return handle_rmc(fields, nf, pvt);
	if (strcmp(sentence, "GSA") == 0) return handle_gsa(s, talker, fields, nf, pvt, sv);
	if (strcmp(sentence, "GSV") == 0) return handle_gsv(s, talker, fields, nf, sv);
	return 0;
}
