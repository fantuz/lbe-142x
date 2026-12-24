/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 lbe-142x contributors
 */
#include "lbe_settings.h"
#include "lbe_model.h"
#include "lbe_platform.h"

#include <stdio.h>
#include <string.h>

/* Pause between two commands, and between two read-backs: the device stores
 * settings in flash before it reports them. */
#define COMMAND_PAUSE_MS 20
#define VERIFY_PAUSE_MS  300
#define VERIFY_TRIES     5

#define BIT(k) (1u << (k))
#define HAS(s, k) (((s)->has & BIT(k)) != 0)

static const char *const names[LBE_SETTING_COUNT] = {
	"f1", "f1t", "f2", "f2t", "out", "out1", "out2",
	"pll", "pps", "pwr1", "pwr2", "drive"
};

static int is_frequency(enum lbe_setting k) { return k <= LBE_SET_F2T; }

const char *lbe_setting_name(enum lbe_setting k) { return names[k]; }

const char *lbe_change_state_name(enum lbe_change_state s) {
	switch (s) {
	case LBE_CHANGE_PLANNED:      return "dry_run";
	case LBE_CHANGE_SENT:         return "sent";
	case LBE_CHANGE_CONFIRMED:    return "confirmed";
	case LBE_CHANGE_NOT_REPORTED: return "not_reported";
	default:                      return "different";
	}
}

int lbe_setting_find(const char *name) {
	for (int k = 0; k < LBE_SETTING_COUNT; k++)
		if (strcmp(name, names[k]) == 0) return k;
	return -1;
}

static char lower(char c) {
	return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static int is_digit(char c) { return c >= '0' && c <= '9'; }

int lbe_parse_frequency(const char *text, uint32_t *hz) {
	const char *p = text;
	uint64_t mantissa = 0;
	int scale = 0, digits = 0, point = 0;

	/* Exact decimal arithmetic: mantissa * 10^scale. */
	for (; is_digit(*p) || (*p == '.' && !point); p++) {
		if (*p == '.') { point = 1; continue; }
		if (mantissa > UINT64_MAX / 10 - 1) goto bad;
		mantissa = mantissa * 10 + (uint64_t)(*p - '0');
		if (point) scale--;
		digits++;
	}
	if (!digits) goto bad;

	if (lower(*p) == 'e') {
		int exponent = 0, n = 0;
		p++;
		if (*p == '+') p++;
		for (; is_digit(*p) && n < 3; p++, n++)
			exponent = exponent * 10 + (*p - '0');
		if (!n) goto bad;
		scale += exponent;
	}
	while (*p == ' ') p++;
	switch (lower(*p)) {
	case 'k': scale += 3; p++; break;
	case 'm': scale += 6; p++; break;
	case 'g': scale += 9; p++; break;
	default: break;
	}
	if (lower(p[0]) == 'h' && lower(p[1]) == 'z') p += 2;
	if (*p) goto bad;

	for (; scale > 0 && mantissa; scale--) {
		if (mantissa > UINT32_MAX) goto range;
		mantissa *= 10;
	}
	for (; scale < 0 && mantissa; scale++) {
		if (mantissa % 10)
			return lbe_fail(LBE_E_PARAM, "invalid frequency '%s': it must be a "
			                "whole number of Hz", text);
		mantissa /= 10;
	}
	if (mantissa > UINT32_MAX) goto range;
	*hz = (uint32_t)mantissa;
	return LBE_OK;
bad:
	return lbe_fail(LBE_E_PARAM, "invalid frequency '%s' (examples: 10000000, "
	                "10M, 10.5MHz, 10e6)", text);
range:
	return lbe_fail(LBE_E_PARAM, "frequency '%s' is too high", text);
}

int lbe_settings_set(struct lbe_settings *s, enum lbe_setting k, const char *text) {
	uint32_t v = 0;
	if (HAS(s, k))
		return lbe_fail(LBE_E_PARAM, "%s is given twice", names[k]);

	if (is_frequency(k)) {
		int rc = lbe_parse_frequency(text, &v);
		if (rc < 0) return rc;
	} else if (k == LBE_SET_DRIVE) {
		if (strcmp(text, "8") == 0)       v = 8;
		else if (strcmp(text, "16") == 0) v = 16;
		else if (strcmp(text, "24") == 0) v = 24;
		else if (strcmp(text, "32") == 0) v = 32;
		else return lbe_fail(LBE_E_PARAM, "invalid value '%s' for drive "
		                     "(allowed: 8, 16, 24, 32)", text);
	} else {
		if (strcmp(text, "0") == 0)      v = 0;
		else if (strcmp(text, "1") == 0) v = 1;
		else return lbe_fail(LBE_E_PARAM, "invalid value '%s' for %s "
		                     "(allowed: 0, 1)", text, names[k]);
	}
	s->value[k] = v;
	s->has |= BIT(k);
	return LBE_OK;
}

static int conflict(const struct lbe_settings *s, enum lbe_setting a, enum lbe_setting b) {
	if (!HAS(s, a) || !HAS(s, b)) return LBE_OK;
	return lbe_fail(LBE_E_PARAM, "%s and %s set the same thing, use one of them",
	                names[a], names[b]);
}

static void rename_setting(struct lbe_settings *s, enum lbe_setting from,
                           enum lbe_setting to, uint32_t value) {
	s->has = (s->has & ~BIT(from)) | BIT(to);
	s->value[to] = value;
}

int lbe_settings_check(struct lbe_settings *s, const struct lbe_model_ops *m) {
	static const enum lbe_setting clash[][2] = {
		{ LBE_SET_F1, LBE_SET_F1T }, { LBE_SET_F2, LBE_SET_F2T },
		{ LBE_SET_OUT, LBE_SET_OUT1 }, { LBE_SET_OUT, LBE_SET_OUT2 },
		{ LBE_SET_PWR1, LBE_SET_DRIVE },
	};
	int rc;
	for (size_t i = 0; i < sizeof clash / sizeof clash[0]; i++)
		if ((rc = conflict(s, clash[i][0], clash[i][1])) < 0) return rc;

	for (int k = 0; k < LBE_SETTING_COUNT; k++) {
		if (!HAS(s, k)) continue;
		int second = k == LBE_SET_F2 || k == LBE_SET_F2T ||
		             k == LBE_SET_OUT2 || k == LBE_SET_PWR2;
		if (second && m->outputs < 2)
			return lbe_fail(LBE_E_UNSUPPORTED, "%s: the %s has only one output",
			                names[k], m->name);
		if (((k == LBE_SET_F1T || k == LBE_SET_F2T) && !m->set_frequency_temp) ||
		    (k == LBE_SET_PLL && !m->set_pll_mode) ||
		    (k == LBE_SET_PPS && !m->set_1pps) ||
		    (k == LBE_SET_DRIVE && !m->set_drive_ma))
			return lbe_fail(LBE_E_UNSUPPORTED, "the %s has no setting '%s'",
			                m->name, names[k]);
		if (!is_frequency((enum lbe_setting)k)) continue;
		if (s->value[k] < m->min_freq || s->value[k] > m->max_freq)
			return lbe_fail(LBE_E_PARAM, "%s: %u Hz is outside the range of the "
			                "%s (%u to %u Hz)", names[k], s->value[k], m->name,
			                m->min_freq, m->max_freq);
		if (m->check_frequency && (rc = m->check_frequency(s->value[k])) < 0)
			return rc;
	}

	if (HAS(s, LBE_SET_OUT)) {
		uint32_t on = s->value[LBE_SET_OUT];
		rename_setting(s, LBE_SET_OUT, LBE_SET_OUT1, on);
		if (m->outputs > 1) {
			s->value[LBE_SET_OUT2] = on;
			s->has |= BIT(LBE_SET_OUT2);
		}
	}
	/* The Mini has four drive levels; the two of --pwr1 are the extremes. */
	if (HAS(s, LBE_SET_PWR1) && m->set_drive_ma)
		rename_setting(s, LBE_SET_PWR1, LBE_SET_DRIVE, s->value[LBE_SET_PWR1] ? 8 : 32);
	return LBE_OK;
}

static int send_setting(struct lbe_device *dev, enum lbe_setting k, uint32_t v) {
	switch (k) {
	case LBE_SET_F1:    return lbe_set_frequency(dev, 1, v);
	case LBE_SET_F1T:   return lbe_set_frequency_temp(dev, 1, v);
	case LBE_SET_F2:    return lbe_set_frequency(dev, 2, v);
	case LBE_SET_F2T:   return lbe_set_frequency_temp(dev, 2, v);
	case LBE_SET_PLL:   return lbe_set_pll_mode(dev, (int)v);
	case LBE_SET_PPS:   return lbe_set_1pps(dev, (int)v);
	case LBE_SET_PWR1:  return lbe_set_power_level(dev, 1, (int)v);
	case LBE_SET_PWR2:  return lbe_set_power_level(dev, 2, (int)v);
	case LBE_SET_DRIVE: return lbe_set_drive_ma(dev, v);
	default:            return lbe_fail(LBE_E_PARAM, "cannot send '%s'", names[k]);
	}
}

/* Both outputs share one command, so an output that is not mentioned keeps
 * the state the device reports. */
static int output_states(struct lbe_device *dev, const struct lbe_settings *s,
                         int on[2]) {
	on[0] = HAS(s, LBE_SET_OUT1) ? (int)s->value[LBE_SET_OUT1] : LBE_UNKNOWN;
	on[1] = HAS(s, LBE_SET_OUT2) ? (int)s->value[LBE_SET_OUT2] : LBE_UNKNOWN;
	if (lbe_get_model(dev)->outputs < 2) { on[1] = 0; return LBE_OK; }
	if (on[0] >= 0 && on[1] >= 0) return LBE_OK;

	struct lbe_status st;
	int rc = lbe_get_device_status(dev, &st, 0);
	if (rc < 0) return rc;
	for (int i = 0; i < 2; i++)
		if (on[i] < 0) on[i] = st.out_enabled[i] == 1;
	return LBE_OK;
}

static void record(struct lbe_change *out, int *count, enum lbe_setting k,
                   uint32_t v, int dry_run) {
	struct lbe_change *c = &out[(*count)++];
	c->setting  = k;
	c->value    = v;
	c->reported = 0;
	c->state    = dry_run ? LBE_CHANGE_PLANNED : LBE_CHANGE_SENT;
}

int lbe_settings_apply(struct lbe_device *dev, const struct lbe_settings *s,
                       int dry_run, struct lbe_change *out, int *count) {
	int on[2] = { 0, 0 };
	int outputs = HAS(s, LBE_SET_OUT1) || HAS(s, LBE_SET_OUT2);
	int turns_on = (HAS(s, LBE_SET_OUT1) && s->value[LBE_SET_OUT1]) ||
	               (HAS(s, LBE_SET_OUT2) && s->value[LBE_SET_OUT2]);
	int rc = LBE_OK;
	*count = 0;
	if (outputs && (rc = output_states(dev, s, on)) < 0) return rc;

	/* pass 0: outputs off; pass 1: everything else; pass 2: outputs on, so
	 * that no output runs with settings that are about to change. */
	for (int pass = 0; pass < 3; pass++) {
		if (pass != 1) {
			if (!outputs || turns_on != (pass == 2)) continue;
			if (!dry_run) {
				if (*count) lbe_sleep_ms(COMMAND_PAUSE_MS);
				if ((rc = lbe_set_outputs(dev, on[0], on[1])) < 0) return rc;
			}
			if (HAS(s, LBE_SET_OUT1))
				record(out, count, LBE_SET_OUT1, s->value[LBE_SET_OUT1], dry_run);
			if (HAS(s, LBE_SET_OUT2))
				record(out, count, LBE_SET_OUT2, s->value[LBE_SET_OUT2], dry_run);
			continue;
		}
		for (int k = 0; k < LBE_SETTING_COUNT; k++) {
			if (!HAS(s, k) || k == LBE_SET_OUT1 || k == LBE_SET_OUT2) continue;
			if (!dry_run) {
				if (*count) lbe_sleep_ms(COMMAND_PAUSE_MS);
				rc = send_setting(dev, (enum lbe_setting)k, s->value[k]);
				if (rc < 0) return rc;
			}
			record(out, count, (enum lbe_setting)k, s->value[k], dry_run);
		}
	}
	return LBE_OK;
}

int lbe_settings_reported(const struct lbe_status *st, enum lbe_setting k,
                          uint32_t *value) {
	int v;
	switch (k) {
	case LBE_SET_F1:
	case LBE_SET_F1T:   *value = st->frequency[0]; return st->frequency_exact;
	case LBE_SET_F2:
	case LBE_SET_F2T:   *value = st->frequency[1]; return 1;
	case LBE_SET_OUT1:  v = st->out_enabled[0]; break;
	case LBE_SET_OUT2:  v = st->out_enabled[1]; break;
	case LBE_SET_PLL:   v = st->fll_enabled;    break;
	case LBE_SET_PPS:   v = st->pps_enabled;    break;
	case LBE_SET_PWR1:  v = st->low_power[0];   break;
	case LBE_SET_PWR2:  v = st->low_power[1];   break;
	case LBE_SET_DRIVE: v = st->drive_ma;       break;
	default:            v = LBE_UNKNOWN;        break;
	}
	if (v < 0) return 0;
	*value = (uint32_t)v;
	return 1;
}

int lbe_settings_verify(struct lbe_device *dev, struct lbe_change *c, int count) {
	int different = 0;
	for (int attempt = 0; attempt < VERIFY_TRIES; attempt++) {
		struct lbe_status st;
		lbe_sleep_ms(VERIFY_PAUSE_MS);
		int rc = lbe_get_device_status(dev, &st, 0);
		if (rc < 0)
			return lbe_fail(rc, "the settings were sent but could not be read "
			                "back: %s", lbe_error_text());
		different = 0;
		for (int i = 0; i < count; i++) {
			uint32_t got = 0;
			/* An inexact frequency counts as reported, and as different. */
			int known = lbe_settings_reported(&st, c[i].setting, &got) ||
			            is_frequency(c[i].setting);
			c[i].reported = got;
			c[i].state = !known ? LBE_CHANGE_NOT_REPORTED :
			             got == c[i].value ? LBE_CHANGE_CONFIRMED :
			                                 LBE_CHANGE_DIFFERENT;
			if (c[i].state == LBE_CHANGE_DIFFERENT) different++;
		}
		if (!different) return LBE_OK;
	}
	return lbe_fail(LBE_E_VERIFY, "%d of %d settings read back differently",
	                different, count);
}

/* --- settings file ------------------------------------------------------ */

static char *trim(char *s) {
	while (*s == ' ' || *s == '\t') s++;
	size_t n = strlen(s);
	while (n && strchr(" \t\r\n", s[n - 1])) s[--n] = '\0';
	return s;
}

int lbe_settings_load(struct lbe_settings *s, const char *path) {
	FILE *f = fopen(path, "r");
	if (!f) return lbe_fail(LBE_E_FILE, "cannot read %s", path);

	char line[256];
	int number = 0, rc = LBE_OK;
	uint32_t before = s->has;
	while (rc == LBE_OK && fgets(line, sizeof line, f)) {
		number++;
		if (!strchr(line, '\n') && !feof(f)) {
			rc = lbe_fail(LBE_E_PARAM, "%s, line %d: line too long", path, number);
			break;
		}
		char *hash = strchr(line, '#');
		if (hash) *hash = '\0';
		char *key = trim(line);
		if (!*key) continue;
		char *eq = strchr(key, '=');
		if (!eq) {
			rc = lbe_fail(LBE_E_PARAM, "%s, line %d: expected 'key = value'",
			              path, number);
			break;
		}
		*eq = '\0';
		key = trim(key);
		char *value = trim(eq + 1);
		int k = lbe_setting_find(key);
		if (strcmp(key, "model") == 0)
			snprintf(s->model, sizeof s->model, "%s", value);
		else if (strcmp(key, "serial") == 0)
			snprintf(s->serial, sizeof s->serial, "%s", value);
		else if (strcmp(key, "firmware") == 0)
			continue;  /* for the reader only */
		else if (k < 0)
			rc = lbe_fail(LBE_E_PARAM, "%s, line %d: unknown key '%s'",
			              path, number, key);
		else if (lbe_settings_set(s, (enum lbe_setting)k, value) < 0)
			rc = lbe_fail(LBE_E_PARAM, "%s, line %d: %s", path, number,
			              lbe_error_text());
	}
	if (rc == LBE_OK && ferror(f))
		rc = lbe_fail(LBE_E_FILE, "cannot read %s", path);
	fclose(f);
	if (rc == LBE_OK && s->has == before)
		rc = lbe_fail(LBE_E_PARAM, "%s contains no settings", path);
	return rc;
}

int lbe_settings_save(struct lbe_device *dev, const char *path) {
	static const enum lbe_setting keys[] = {
		LBE_SET_F1, LBE_SET_OUT1, LBE_SET_PWR1, LBE_SET_DRIVE,
		LBE_SET_F2, LBE_SET_OUT2, LBE_SET_PWR2, LBE_SET_PPS, LBE_SET_PLL,
	};
	const struct lbe_usb_info *info = lbe_get_info(dev);
	const struct lbe_model_ops *m = lbe_get_model(dev);
	struct lbe_status st;
	int rc = lbe_get_device_status(dev, &st, 0);
	if (rc < 0) return rc;
	if (!st.frequency_exact)
		return lbe_fail(LBE_E_UNSUPPORTED, "OUT1 is not set to a whole number of "
		                "Hz, which a settings file cannot hold");

	char text[1024], now[32], firmware[16];
	lbe_utc_now(now, sizeof now);
	lbe_firmware_text(info, firmware, sizeof firmware);
	size_t n = 0;
	n += (size_t)snprintf(text + n, sizeof text - n,
	                      "# Settings of a Leo Bodnar GPS clock, saved %s\n"
	                      "# by lbe-142x " LBE_VERSION ". Load with --restore.\n"
	                      "model = %s\n", now, m->name);
	if (info->serial[0])
		n += (size_t)snprintf(text + n, sizeof text - n, "serial = %s\n", info->serial);
	if (firmware[0])
		n += (size_t)snprintf(text + n, sizeof text - n, "firmware = %s\n", firmware);
	for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++) {
		uint32_t v = 0;
		if ((keys[i] == LBE_SET_F2 && m->outputs < 2) ||
		    !lbe_settings_reported(&st, keys[i], &v)) continue;
		n += (size_t)snprintf(text + n, sizeof text - n, "%s = %u\n", names[keys[i]], v);
	}
	return lbe_write_file(path, text, n);
}
