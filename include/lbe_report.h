/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 lbe-142x contributors
 */
#ifndef LBE_REPORT_H
#define LBE_REPORT_H

#include "lbe_device.h"
#include "lbe_json.h"
#include "lbe_settings.h"

/* Text and JSON output shared by the commands. */

int  lbe_is_locked(const struct lbe_status *st);  /* GPS and PLL lock known and good */

void report_device_text(const struct lbe_usb_info *info);
void report_device_json(struct lbe_json *j, const struct lbe_usb_info *info);

void report_status_text(const struct lbe_model_ops *m, const struct lbe_status *st);
void report_status_json(struct lbe_json *j, const struct lbe_model_ops *m,
                        const struct lbe_status *st);
/* One line for --watch. */
void report_status_line(const struct lbe_usb_info *info, const struct lbe_status *st);

void report_changes_text(const struct lbe_change *c, int count);
void report_changes_json(struct lbe_json *j, const struct lbe_change *c, int count);

/* "error": {...} member. */
void report_error_json(struct lbe_json *j, int code);

/* Check access, settings, lock, antenna and the GPS port of every matching
 * device without changing anything. Returns an exit code. */
int lbe_doctor(const struct lbe_selector *sel, int json);

#endif
