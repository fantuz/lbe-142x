/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 lbe-142x contributors
 */
#include "lbe_json.h"

#include <inttypes.h>

static void put_string(FILE *f, const char *s) {
	fputc('"', f);
	for (; *s; s++) {
		unsigned char c = (unsigned char)*s;
		if (c == '"' || c == '\\') { fputc('\\', f); fputc(c, f); }
		else if (c < 0x20 || c == 0x7F) fprintf(f, "\\u%04x", c);
		else fputc(c, f);
	}
	fputc('"', f);
}

static void begin_value(struct lbe_json *j, const char *key) {
	uint32_t bit = 1u << j->depth;
	if (j->used & bit) fputs(", ", j->f);
	j->used |= bit;
	if (key) { put_string(j->f, key); fputs(": ", j->f); }
}

static void open_container(struct lbe_json *j, const char *key, char c) {
	begin_value(j, key);
	fputc(c, j->f);
	if (j->depth < 31) j->depth++;
	j->used &= ~(1u << j->depth);
}

static void close_container(struct lbe_json *j, char c) {
	if (j->depth > 0) j->depth--;
	fputc(c, j->f);
}

void json_init(struct lbe_json *j, FILE *f) {
	j->f = f;
	j->depth = 0;
	j->used = 0;
}

void json_obj(struct lbe_json *j, const char *key) { open_container(j, key, '{'); }
void json_obj_end(struct lbe_json *j)              { close_container(j, '}'); }
void json_arr(struct lbe_json *j, const char *key) { open_container(j, key, '['); }
void json_arr_end(struct lbe_json *j)              { close_container(j, ']'); }

void json_null(struct lbe_json *j, const char *key) {
	begin_value(j, key);
	fputs("null", j->f);
}

void json_str(struct lbe_json *j, const char *key, const char *v) {
	if (!v || !v[0]) { json_null(j, key); return; }
	begin_value(j, key);
	put_string(j->f, v);
}

void json_int(struct lbe_json *j, const char *key, int64_t v) {
	begin_value(j, key);
	fprintf(j->f, "%" PRId64, v);
}

void json_tri(struct lbe_json *j, const char *key, int v) {
	if (v < 0) { json_null(j, key); return; }
	begin_value(j, key);
	fputs(v ? "true" : "false", j->f);
}

void json_fixed(struct lbe_json *j, const char *key, int64_t v, int decimals) {
	int64_t div = 1;
	for (int i = 0; i < decimals; i++) div *= 10;
	int64_t a = v < 0 ? -v : v;
	begin_value(j, key);
	fprintf(j->f, "%s%" PRId64 ".%0*" PRId64, v < 0 ? "-" : "",
	        a / div, decimals, a % div);
}

void json_end_line(struct lbe_json *j) {
	fputc('\n', j->f);
	fflush(j->f);
	json_init(j, j->f);
}
