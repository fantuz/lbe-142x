/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 lbe-142x contributors
 */
#ifndef LBE_SETTINGS_H
#define LBE_SETTINGS_H

#include <stddef.h>
#include <stdint.h>
#include "lbe_device.h"

/* One entry per setting. The names in lbe_setting_name() are both the
 * command line options (with "--") and the keys of a settings file. */
enum lbe_setting {
	LBE_SET_F1, LBE_SET_F1T, LBE_SET_F2, LBE_SET_F2T,
	LBE_SET_OUT, LBE_SET_OUT1, LBE_SET_OUT2,
	LBE_SET_PLL, LBE_SET_PPS,
	LBE_SET_PWR1, LBE_SET_PWR2, LBE_SET_DRIVE,
	LBE_SETTING_COUNT
};

struct lbe_settings {
	uint32_t has;                      /* bit n: value[n] is set */
	uint32_t value[LBE_SETTING_COUNT];
	/* From a settings file; "" if absent. */
	char     model[16];
	char     serial[64];
};

enum lbe_change_state {
	LBE_CHANGE_PLANNED,       /* dry run */
	LBE_CHANGE_SENT,          /* sent, not compared (yet) */
	LBE_CHANGE_CONFIRMED,     /* the device reports the new value */
	LBE_CHANGE_NOT_REPORTED,  /* this model does not report the setting */
	LBE_CHANGE_DIFFERENT      /* the device reports another value */
};

struct lbe_change {
	enum lbe_setting      setting;
	uint32_t              value;
	uint32_t              reported;   /* for LBE_CHANGE_DIFFERENT */
	enum lbe_change_state state;
};

const char *lbe_setting_name(enum lbe_setting k);
const char *lbe_change_state_name(enum lbe_change_state s);

/* "10000000", "10M", "10.5 MHz", "10e6", "440kHz": a whole number of Hz. */
int lbe_parse_frequency(const char *text, uint32_t *hz);

/* Setting named `name` (without "--"), or -1. */
int lbe_setting_find(const char *name);

/* Parse and store a value. LBE_E_PARAM for an invalid value or a setting
 * given twice. */
int lbe_settings_set(struct lbe_settings *s, enum lbe_setting k, const char *text);

/* Check everything against the model before the first command is sent, and
 * translate --out and --pwr1 into what the model has. */
int lbe_settings_check(struct lbe_settings *s, const struct lbe_model_ops *m);

/* Send the settings: outputs that go off first, outputs that go on last.
 * Changes are recorded in `out` (LBE_SETTING_COUNT entries). On an error
 * *count tells how many settings had already been sent. */
int lbe_settings_apply(struct lbe_device *dev, const struct lbe_settings *s,
                       int dry_run, struct lbe_change *out, int *count);

/* Read the device back and compare. LBE_E_VERIFY if something differs. */
int lbe_settings_verify(struct lbe_device *dev, struct lbe_change *c, int count);

/* Value of a setting in a status. Returns 0 if the model does not report it. */
int lbe_settings_reported(const struct lbe_status *st, enum lbe_setting k,
                          uint32_t *value);

/* Settings file: "key = value" lines, "#" starts a comment. */
int lbe_settings_load(struct lbe_settings *s, const char *path);
int lbe_settings_save(struct lbe_device *dev, const char *path);

#endif
