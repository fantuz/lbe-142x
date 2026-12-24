/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2024-2026 Benjamin Vernoux
 */
#include "lbe_device.h"
#include "lbe_common.h"
#include "lbe_json.h"
#include "lbe_model.h"
#include "lbe_platform.h"
#include "lbe_report.h"
#include "lbe_settings.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* --- help --------------------------------------------------------------- */

#define H1420 1u
#define H1421 2u  /* and 1423 */
#define HMINI 4u
#define HALL  7u

struct help_line {
	unsigned    models;
	const char *option;
	const char *text;
};

static const struct help_line help_lines[] = {
	{ HALL,          "Settings (checked against the model before anything is sent, read back afterwards)", NULL },
	{ HALL,          "--f1 <freq>",          "Set OUT1 frequency, save to flash" },
	{ H1420 | H1421, "--f1t <freq>",         "Set OUT1 temporary frequency" },
	{ H1421,         "--f2 <freq>",          "Set OUT2 frequency, save to flash" },
	{ H1421,         "--f2t <freq>",         "Set OUT2 temporary frequency" },
	{ HALL,          "",                     "<freq> is a whole number of Hz: 10000000, 10M, 10.5MHz, 10e6" },
	{ HALL,          "--out <0|1>",          "Disable or enable the output(s)" },
	{ H1421,         "--out1 <0|1>",         "Disable or enable OUT1 only" },
	{ H1421,         "--out2 <0|1>",         "Disable or enable OUT2 only" },
	{ H1420 | H1421, "--pll <0|1>",          "Set PLL(0) or FLL(1) mode" },
	{ H1421,         "--pps <0|1>",          "Disable or enable 1PPS on OUT1" },
	{ HALL,          "--pwr1 <0|1>",         "Set OUT1 power level: normal(0) or low(1)" },
	{ H1421,         "--pwr2 <0|1>",         "Set OUT2 power level: normal(0) or low(1)" },
	{ HMINI,         "--drive <8|16|24|32>", "Set OUT1 drive strength in mA" },
	{ HALL,          "--restore <file>",     "Apply the settings of a file (from --backup, or your own preset)" },
	{ HALL,          "--force",              "Restore the file of another clock of the same model" },
	{ HALL,          "--dry-run",            "Check and show the changes, send nothing" },
	{ HALL,          "--no-verify",          "Do not read the settings back" },

	{ HALL,          "Information", NULL },
	{ HALL,          "--list",               "List the attached devices with serial number and firmware" },
	{ HALL,          "--status",             "Show lock state and settings" },
	{ HALL,          "--check",              "Like --status, with exit code 3 unless GPS and PLL are locked" },
	{ HALL,          "--watch <seconds>",    "Repeat --status, one line each time" },
	{ HALL,          "--backup <file>",      "Save the settings to a file, before any change" },
	{ HALL,          "--doctor",             "Check access, settings, antenna and lock of each device" },
	{ HALL,          "--monitor",            "Live GPS display (UTC, lat/lon, altitude, CNR bars)" },
	{ HALL,          "--no-position",        "Leave the position out of --monitor" },
	{ H1420 | H1421, "--port <name>",        "Serial port for --monitor (e.g. COM12 or /dev/ttyACM0)" },
	{ HALL,          "--count <n>",          "Stop --watch or --monitor after n updates" },
	{ HMINI,         "--gps-info",           "Print u-blox GPS module SW/HW version (UBX-MON-VER)" },
	{ HALL,          "--blink",              "Blink output LED(s) for 3 seconds" },
	{ HALL,          "--json",               "Print JSON instead of text" },

	{ HALL,          "Device selection (needed when more than one is attached)", NULL },
	{ HALL,          "--serial <serial>",    "By serial number, see --list" },
	{ HALL,          "--device <path>",      "By path, see --list" },
	{ HALL,          "--pid <0xNNNN>",       "By model: 0x2443=1420, 0x2444=1421, 0x226f=1423, 0x2211=Mini" },

	{ HALL,          "--help, --version",    "Show this help or the version" },
};

/* With exactly one device attached the help shows only what it supports. */
static void print_usage(void) {
	struct lbe_usb_info found[LBE_MAX_DEVICES];
	unsigned models = HALL;
	if (lbe_find_devices(NULL, found, LBE_MAX_DEVICES) == 1) {
		const struct lbe_model_ops *m = lbe_model_by_pid(found[0].pid);
		models = found[0].pid == PID_LBE_1420 ? H1420 :
		         found[0].pid == PID_LBE_MINI ? HMINI : H1421;
		printf("Options for the attached %s (%u to %u Hz):\n", m->name,
		       m->min_freq, m->max_freq);
	}
	printf("Usage: lbe-142x [OPTIONS]\n");
	for (size_t i = 0; i < sizeof help_lines / sizeof help_lines[0]; i++) {
		const struct help_line *h = &help_lines[i];
		if (!(h->models & models)) continue;
		if (!h->text) { printf("\n%s:\n", h->option); continue; }
		printf("  %-22s %s", h->option, h->text);
		if (models == HALL && h->models != HALL)
			printf(" (%s%s%s)",
			       h->models & H1420 ? (h->models & H1421 ? "1420, " : "1420") : "",
			       h->models & H1421 ? "1421, 1423" : "",
			       h->models & HMINI ? "Mini" : "");
		printf("\n");
	}
	printf("\nExit codes: 0 ok, 1 device or file error, 2 invalid option or value,\n"
	       "3 not locked (--check), 4 the device reports other settings than sent.\n");
}

/* --- command line ------------------------------------------------------- */

struct cli {
	struct lbe_selector sel;
	struct lbe_settings settings;
	struct lbe_monitor_opts monitor_opts;
	const char *backup;
	const char *restore;
	unsigned watch;
	int help, version, list, doctor, status, check, blink, monitor, gps_info;
	int json, dry_run, no_verify, force;
	int rawdump, rawdump_ms;
	uint8_t rawdump_ep;
};

static int parse_number(const char *option, const char *text, unsigned long max,
                        unsigned long *out) {
	char *end;
	unsigned long v = strtoul(text, &end, 0);
	if (text[0] < '0' || text[0] > '9' || *end || v < 1 || v > max)
		return lbe_fail(LBE_E_PARAM, "invalid value '%s' for %s", text, option);
	*out = v;
	return LBE_OK;
}

static int parse_args(int argc, char **argv, struct cli *c) {
	struct flag { const char *name; int *target; } flags[] = {
		{ "--help", &c->help }, { "-h", &c->help }, { "--version", &c->version },
		{ "--list", &c->list }, { "--doctor", &c->doctor },
		{ "--status", &c->status }, { "--check", &c->check },
		{ "--blink", &c->blink }, { "--monitor", &c->monitor },
		{ "--gps-info", &c->gps_info }, { "--json", &c->json },
		{ "--dry-run", &c->dry_run }, { "--no-verify", &c->no_verify },
		{ "--force", &c->force },
		{ "--no-position", &c->monitor_opts.hide_position },
	};
	struct text { const char *name; const char **target; } texts[] = {
		{ "--serial", &c->sel.serial }, { "--device", &c->sel.path },
		{ "--backup", &c->backup }, { "--restore", &c->restore },
		{ "--port", &c->monitor_opts.port },
	};
	int rc;

	/* First, so that errors in the other options are reported as JSON too. */
	for (int i = 1; i < argc; i++)
		if (strcmp(argv[i], "--json") == 0) c->json = 1;

	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		const char *value = i + 1 < argc ? argv[i + 1] : NULL;
		size_t k;
		unsigned long n = 0;

		for (k = 0; k < sizeof flags / sizeof flags[0]; k++)
			if (strcmp(a, flags[k].name) == 0) break;
		if (k < sizeof flags / sizeof flags[0]) { *flags[k].target = 1; continue; }

		if (strcmp(a, "--rawdump") == 0) {
			/* Hidden RE helper: --rawdump [ep] [ms]. Defaults ep=0x81,
			 * duration=2000. Reads interrupt-IN and hex-dumps frames. */
			c->rawdump = 1;
			c->rawdump_ep = 0x81;
			c->rawdump_ms = 2000;
			if (value && value[0] == '0') {
				if ((rc = parse_number(a, value, 0xFF, &n)) < 0) return rc;
				c->rawdump_ep = (uint8_t)n;
				i++;
				if (i + 1 < argc && argv[i + 1][0] != '-') {
					if ((rc = parse_number(a, argv[++i], 3600000, &n)) < 0) return rc;
					c->rawdump_ms = (int)n;
				}
			}
			continue;
		}

		int setting = strncmp(a, "--", 2) == 0 ? lbe_setting_find(a + 2) : -1;
		for (k = 0; k < sizeof texts / sizeof texts[0]; k++)
			if (strcmp(a, texts[k].name) == 0) break;
		int is_text  = k < sizeof texts / sizeof texts[0];
		int is_pid   = strcmp(a, "--pid") == 0;
		int is_watch = strcmp(a, "--watch") == 0;
		int is_count = strcmp(a, "--count") == 0;
		if (setting < 0 && !is_text && !is_pid && !is_watch && !is_count)
			return lbe_fail(LBE_E_PARAM, "unknown option '%s', see --help", a);
		if (!value || strncmp(value, "--", 2) == 0)
			return lbe_fail(LBE_E_PARAM, "%s needs a value", a);
		i++;

		if (is_text) {
			*texts[k].target = value;
		} else if (setting >= 0) {
			rc = lbe_settings_set(&c->settings, (enum lbe_setting)setting, value);
			if (rc < 0) return rc;
		} else {
			unsigned long max = is_pid ? 0xFFFF : is_watch ? 86400 : 1000000000;
			if ((rc = parse_number(a, value, max, &n)) < 0) return rc;
			if (is_pid)        c->sel.pid = (uint16_t)n;
			else if (is_watch) c->watch = (unsigned)n;
			else               c->monitor_opts.count = (unsigned)n;
		}
	}
	c->monitor_opts.json = c->json;

	if (c->watch && c->monitor)
		return lbe_fail(LBE_E_PARAM, "--watch and --monitor cannot be combined");
	if (c->restore && (rc = lbe_settings_load(&c->settings, c->restore)) < 0)
		return rc;
	return LBE_OK;
}

/* --- commands ----------------------------------------------------------- */

static int print_error(const struct cli *c, int code) {
	if (c->json) {
		struct lbe_json j;
		json_init(&j, stdout);
		json_obj(&j, NULL);
		json_tri(&j, "ok", 0);
		report_error_json(&j, code);
		json_obj_end(&j);
		json_end_line(&j);
	} else {
		fprintf(stderr, "Error: %s\n", lbe_error_text());
	}
	return lbe_error_exit_code(code);
}

static int list_devices(const struct cli *c) {
	struct lbe_usb_info found[LBE_MAX_DEVICES];
	int n = lbe_find_devices(&c->sel, found, LBE_MAX_DEVICES);
	if (n < 0) return print_error(c, n);
	if (c->json) {
		struct lbe_json j;
		json_init(&j, stdout);
		json_obj(&j, NULL);
		json_arr(&j, "devices");
		for (int i = 0; i < n; i++) {
			json_obj(&j, NULL);
			report_device_json(&j, &found[i]);
			json_obj_end(&j);
		}
		json_arr_end(&j);
		json_tri(&j, "ok", n > 0);
		json_obj_end(&j);
		json_end_line(&j);
	} else {
		for (int i = 0; i < n; i++) report_device_text(&found[i]);
		if (n == 0) fprintf(stderr, "No LBE-1420, 1421, 1423 or Mini found\n");
	}
	return n > 0 ? LBE_EXIT_OK : LBE_EXIT_DEVICE;
}

/* A settings file belongs to a model and, if it names one, to one clock. */
static int check_origin(const struct cli *c, const struct lbe_device *dev) {
	const struct lbe_usb_info *info = lbe_get_info(dev);
	const char *model = lbe_get_model(dev)->name;
	if (c->settings.model[0] && strcmp(c->settings.model, model) != 0)
		return lbe_fail(LBE_E_PARAM, "%s is for an %s, this is an %s",
		                c->restore, c->settings.model, model);
	if (c->settings.serial[0] && strcmp(c->settings.serial, info->serial) != 0 && !c->force)
		return lbe_fail(LBE_E_PARAM, "%s is from the clock with serial %s, this is "
		                "%s. Use --force to apply it anyway", c->restore,
		                c->settings.serial, info->serial[0] ? info->serial : "unknown");
	return LBE_OK;
}

static void print_gps_info(struct lbe_json *j, int json, const struct lbe_gps_info *g) {
	if (json) {
		json_obj(j, "gps_module");
		json_str(j, "software", g->sw_version);
		json_str(j, "hardware", g->hw_version);
		json_arr(j, "extensions");
		for (int i = 0; i < g->extension_count; i++) json_str(j, NULL, g->extensions[i]);
		json_arr_end(j);
		json_obj_end(j);
		return;
	}
	printf("u-blox GPS module:\n");
	printf("  SW version : %s\n", g->sw_version);
	printf("  HW version : %s\n", g->hw_version);
	for (int i = 0; i < g->extension_count; i++)
		printf("  Extension %d: %s\n", i + 1, g->extensions[i]);
}

/* Everything that is done once and ends up in one JSON object. */
static int run_once(const struct cli *c, struct lbe_device *dev,
                    struct lbe_settings *settings, struct lbe_json *j) {
	const struct lbe_model_ops *m = lbe_get_model(dev);
	int rc;

	/* First everything that can be refused, then the backup, then writes. */
	if (settings->has) {
		if ((rc = check_origin(c, dev)) < 0) return rc;
		if ((rc = lbe_settings_check(settings, m)) < 0) return rc;
	}
	if (c->backup) {
		if ((rc = lbe_settings_save(dev, c->backup)) < 0) return rc;
		if (c->json) json_str(j, "backup", c->backup);
		else         printf("  Settings saved to %s\n", c->backup);
	}
	if (settings->has) {
		struct lbe_change changes[LBE_SETTING_COUNT];
		int count = 0;
		rc = lbe_settings_apply(dev, settings, c->dry_run, changes, &count);
		if (rc == LBE_OK && !c->dry_run && !c->no_verify)
			rc = lbe_settings_verify(dev, changes, count);
		if (c->json) report_changes_json(j, changes, count);
		else         report_changes_text(changes, count);
		if (rc < 0) return rc;
	}
	if (c->blink && !c->dry_run) {
		if ((rc = lbe_blink_leds(dev)) < 0) return rc;
		if (!c->json) printf("  Blink LED(s)\n");
	}
	if (c->gps_info) {
		struct lbe_gps_info g;
		if ((rc = lbe_gps_info(dev, &g)) < 0) return rc;
		print_gps_info(j, c->json, &g);
	}
	if (c->rawdump && (rc = lbe_rawdump(dev, c->rawdump_ep, c->rawdump_ms)) < 0)
		return rc;
	return LBE_OK;
}

static int print_status(const struct cli *c, struct lbe_device *dev,
                        struct lbe_json *j, int *locked) {
	struct lbe_status st;
	int rc = lbe_get_device_status(dev, &st, 1);
	if (rc < 0) return rc;
	*locked = lbe_is_locked(&st);
	if (c->json) report_status_json(j, lbe_get_model(dev), &st);
	else         report_status_text(lbe_get_model(dev), &st);
	return LBE_OK;
}

/* Reads the status again and again; a clock that is unplugged is reported
 * and picked up again when it comes back. */
static int watch(const struct cli *c, struct lbe_device **dev) {
	const struct lbe_usb_info info = *lbe_get_info(*dev);
	struct lbe_selector same = { 0 };
	same.pid = info.pid;
	if (info.serial[0]) same.serial = info.serial;
	else                same.path = info.path;
	int rc = LBE_OK, locked = 0;

	for (unsigned n = 0; !c->monitor_opts.count || n < c->monitor_opts.count; n++) {
		struct lbe_status st;
		if (n) lbe_sleep_ms((int)c->watch * 1000);
		rc = *dev ? LBE_OK : lbe_open_device(&same, dev);
		if (rc == LBE_OK) rc = lbe_get_device_status(*dev, &st, 1);
		locked = rc == LBE_OK && lbe_is_locked(&st);

		if (c->json) {
			struct lbe_json j;
			char now[32];
			lbe_utc_now(now, sizeof now);
			json_init(&j, stdout);
			json_obj(&j, NULL);
			json_str(&j, "time", now);
			json_str(&j, "model", lbe_model_by_pid(info.pid)->name);
			json_str(&j, "serial", info.serial);
			if (rc == LBE_OK) report_status_json(&j, lbe_get_model(*dev), &st);
			else              report_error_json(&j, rc);
			json_tri(&j, "ok", rc == LBE_OK);
			json_obj_end(&j);
			json_end_line(&j);
		} else if (rc == LBE_OK) {
			report_status_line(&info, &st);
		} else {
			fprintf(stderr, "Error: %s\n", lbe_error_text());
		}
		if (rc < 0) {
			lbe_close_device(*dev);
			*dev = NULL;
		}
	}
	if (rc < 0) return lbe_error_exit_code(rc);
	return c->check && !locked ? LBE_EXIT_NOT_LOCKED : LBE_EXIT_OK;
}

static int run_device(struct cli *c) {
	struct lbe_device *dev;
	int rc = lbe_open_device(&c->sel, &dev);
	if (rc < 0) return print_error(c, rc);

	int show_status = (c->status || c->check) && !c->watch;
	int once = c->settings.has || c->backup || c->blink || c->gps_info ||
	           c->rawdump || show_status;
	int locked = 1;

	if (once) {
		struct lbe_json j;
		json_init(&j, stdout);
		if (c->json) {
			json_obj(&j, NULL);
			json_obj(&j, "device");
			report_device_json(&j, lbe_get_info(dev));
			json_obj_end(&j);
		} else {
			printf("Connected to ");
			report_device_text(lbe_get_info(dev));
		}
		rc = run_once(c, dev, &c->settings, &j);
		if (rc == LBE_OK && show_status) rc = print_status(c, dev, &j, &locked);
		if (c->json) {
			if (rc < 0) report_error_json(&j, rc);
			json_tri(&j, "ok", rc == LBE_OK);
			json_obj_end(&j);
			json_end_line(&j);
		} else if (rc < 0) {
			fflush(stdout);
			fprintf(stderr, "Error: %s\n", lbe_error_text());
		}
	}

	int code = lbe_error_exit_code(rc);
	if (code == LBE_EXIT_OK && c->check && !locked) code = LBE_EXIT_NOT_LOCKED;
	if (code == LBE_EXIT_OK && c->watch) {
		code = watch(c, &dev);
	} else if (code == LBE_EXIT_OK && c->monitor) {
		rc = lbe_monitor(dev, &c->monitor_opts);
		if (rc < 0) code = print_error(c, rc);
	}
	lbe_close_device(dev);
	return code;
}

int main(int argc, char *argv[]) {
	static struct cli c;
	int rc = parse_args(argc, argv, &c);

	if (!c.json)
		printf("lbe-142x v" LBE_VERSION " Leo Bodnar LBE-142x / LBE-Mini GPS clock source config\n");
	if (rc < 0) {
		fflush(stdout);
		return print_error(&c, rc);
	}
	if (c.version) return LBE_EXIT_OK;
	if (c.help) {
		print_usage();
		return LBE_EXIT_OK;
	}
	if (c.list)   return list_devices(&c);
	if (c.doctor) return lbe_doctor(&c.sel, c.json);

	if (!c.settings.has && !c.backup && !c.blink && !c.gps_info && !c.rawdump &&
	    !c.status && !c.check && !c.watch && !c.monitor) {
		if (c.json || argc > 1)
			return print_error(&c, lbe_fail(LBE_E_PARAM, "nothing to do, see --help"));
		print_usage();
		return LBE_EXIT_USAGE;
	}
	return run_device(&c);
}
