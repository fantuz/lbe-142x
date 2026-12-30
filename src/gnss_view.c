/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2024-2026 Benjamin Vernoux
 */
#include "gnss_view.h"

#include <stdio.h>
#include <stdint.h>

#include "lbe_json.h"

char gnss_letter(uint8_t gnss) {
	switch (gnss) {
	case 0: return 'G';
	case 1: return 'S';
	case 2: return 'E';
	case 3: return 'C';
	case 4: return 'I';
	case 5: return 'J';
	case 6: return 'R';
	case 7: return 'N';
	default: return '?';
	}
}

static const char *gnss_name(uint8_t gnss) {
	static const char *const names[] = {
		"GPS", "SBAS", "Galileo", "BeiDou", "IMES", "QZSS", "GLONASS", "NavIC"
	};
	return gnss < 8 ? names[gnss] : NULL;
}

static const char *fix_name(uint8_t fix) {
	static const char *const names[] = {
		"No fix", "DR only", "2D", "3D", "GNSS+DR", "Time"
	};
	return fix < 6 ? names[fix] : "?";
}

/* Home cursor + erase-to-end-of-line per row. Avoids the full-screen
 * clear flash that `\033[2J` causes at high redraw rates. A final
 * `\033[J` erases anything below the last drawn row. */
#define CLR_EOL "\033[K"

void gnss_draw(const char *title,
               const struct gnss_pvt *pvt,
               const struct gnss_svinfo *sv,
               int frac_ms, int hide_position) {
	const char *fx = fix_name(pvt->fix_type);

	printf("\033[H");
	printf("%s   (Ctrl-C to exit)" CLR_EOL "\n", title);
	printf("========================================" CLR_EOL "\n" CLR_EOL "\n");
	if (frac_ms >= 0 && frac_ms <= 999) {
		printf("UTC:  %04u-%02u-%02u %02u:%02u:%02u.%03d" CLR_EOL "\n",
		       pvt->year, pvt->month, pvt->day,
		       pvt->hour, pvt->min, pvt->sec, frac_ms);
	} else {
		printf("UTC:  %04u-%02u-%02u %02u:%02u:%02u" CLR_EOL "\n",
		       pvt->year, pvt->month, pvt->day,
		       pvt->hour, pvt->min, pvt->sec);
	}
	if (hide_position || !pvt->has_pos) {
		const char *why = hide_position ? "hidden" : "no fix";
		printf("Lat:  %s" CLR_EOL "\nLon:  %s" CLR_EOL "\nAlt:  %s" CLR_EOL "\n",
		       why, why, why);
	} else {
		printf("Lat:  %+14.7f deg" CLR_EOL "\n", pvt->lat_1e7 * 1e-7);
		printf("Lon:  %+14.7f deg" CLR_EOL "\n", pvt->lon_1e7 * 1e-7);
		printf("Alt:  %+10.3f m (MSL)" CLR_EOL "\n", pvt->hmsl_mm * 1e-3);
	}
	printf("Fix:  %-8s  Sats used: %u" CLR_EOL "\n" CLR_EOL "\n",
	       fx, pvt->num_sv);

	if (sv->valid) {
		printf("Satellites  (G=GPS R=GLO E=Gal C=BDS S=SBAS J=QZSS, "
		       "bar = 2 dB, * = used):" CLR_EOL "\n");
		for (uint8_t i = 0; i < sv->num_ch; i++) {
			uint8_t cno = sv->sats[i].cno;
			if (cno == 0 && !sv->sats[i].used) continue;
			int bars = cno / 2;
			if (bars > 25) bars = 25;
			printf("  %c%-3u  ", gnss_letter(sv->sats[i].gnss_id),
			       sv->sats[i].svid);
			for (int b = 0; b < bars; b++) putchar('#');
			for (int b = bars; b < 25; b++) putchar(' ');
			printf("  %2u dB  %c" CLR_EOL "\n", cno,
			       sv->sats[i].used ? '*' : ' ');
		}
	} else {
		printf("Waiting for satellite data..." CLR_EOL "\n");
	}
}

static void json_ms(struct lbe_json *j, const char *key, int known, uint32_t v) {
	if (known) json_int(j, key, v);
	else       json_null(j, key);
}

void gnss_json(const struct gnss_pvt *pvt, const struct gnss_svinfo *sv,
               const struct gnss_pps *pps, int hide_position) {
	struct lbe_json j;
	char utc[32] = "";
	if (pvt->year)
		snprintf(utc, sizeof utc, "%04u-%02u-%02uT%02u:%02u:%02uZ",
		         pvt->year, pvt->month, pvt->day, pvt->hour, pvt->min, pvt->sec);

	json_init(&j, stdout);
	json_obj(&j, NULL);
	json_str(&j, "utc", utc);
	json_str(&j, "fix", fix_name(pvt->fix_type));
	json_int(&j, "satellites_used", pvt->num_sv);
	if (!hide_position) {
		if (pvt->has_pos) {
			json_fixed(&j, "latitude", pvt->lat_1e7, 7);
			json_fixed(&j, "longitude", pvt->lon_1e7, 7);
			json_fixed(&j, "altitude_msl_m", pvt->hmsl_mm, 3);
		} else {
			json_null(&j, "latitude");
			json_null(&j, "longitude");
			json_null(&j, "altitude_msl_m");
		}
	}
	if (pps) {
		int known = pps->samples > 0;
		json_obj(&j, "pps");
		json_int(&j, "edges", pps->edges);
		json_int(&j, "intervals", pps->samples);
		json_ms(&j, "interval_avg_ms", known, pps->avg_ms);
		json_ms(&j, "interval_min_ms", known, pps->min_ms);
		json_ms(&j, "interval_max_ms", known, pps->max_ms);
		json_ms(&j, "nmea_to_edge_ms", pps->edges > 0, pps->nmea_to_edge_ms);
		json_obj_end(&j);
	} else {
		json_null(&j, "pps");
	}
	json_arr(&j, "satellites");
	for (uint8_t i = 0; sv->valid && i < sv->num_ch; i++) {
		const struct gnss_sv *e = &sv->sats[i];
		json_obj(&j, NULL);
		json_str(&j, "system", gnss_name(e->gnss_id));
		json_int(&j, "id", e->svid);
		json_int(&j, "cno_dbhz", e->cno);
		json_int(&j, "elevation", e->elev);
		json_int(&j, "azimuth", e->azim);
		json_tri(&j, "used", e->used);
		json_obj_end(&j);
	}
	json_arr_end(&j);
	json_obj_end(&j);
	json_end_line(&j);
}
