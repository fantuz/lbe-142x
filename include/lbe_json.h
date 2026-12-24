/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 lbe-142x contributors
 */
#ifndef LBE_JSON_H
#define LBE_JSON_H

#include <stdint.h>
#include <stdio.h>

/* Minimal streaming JSON writer. `key` is NULL inside arrays and for the
 * top-level value. One value per line, no pretty printing. */
struct lbe_json {
	FILE    *f;
	int      depth;
	uint32_t used;  /* bit n: the container at depth n already has a member */
};

void json_init(struct lbe_json *j, FILE *f);
void json_obj(struct lbe_json *j, const char *key);
void json_obj_end(struct lbe_json *j);
void json_arr(struct lbe_json *j, const char *key);
void json_arr_end(struct lbe_json *j);
void json_str(struct lbe_json *j, const char *key, const char *v);  /* NULL or "" -> null */
void json_int(struct lbe_json *j, const char *key, int64_t v);
void json_null(struct lbe_json *j, const char *key);
void json_tri(struct lbe_json *j, const char *key, int v);          /* <0 null, 0 false, else true */
void json_fixed(struct lbe_json *j, const char *key, int64_t v, int decimals);  /* v / 10^decimals */
void json_end_line(struct lbe_json *j);                             /* newline + flush */

#endif
