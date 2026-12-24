/*
 * Settings storage. The file is a CBOR map:
 *   {"brightness": 0..100, "name": tstr, "default_file": tstr, "accel": bstr,
 *    "fast_charging": bool, "charging_led": bool}
 * Unknown keys are skipped and missing ones keep their default.
 *
 * Up to v0.9 the file had "boot" (start mode) and "default_png", "default_gif",
 * "default_lua" instead of default_file. These are converted when loading.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/fs/fs.h>
#include <zephyr/logging/log.h>

#include <zcbor_decode.h>
#include <zcbor_encode.h>
#include <mgmt/mcumgr/util/zcbor_bulk.h>

#include "badge_settings.h"
#include "battery.h"
#include "media_files.h"

LOG_MODULE_REGISTER(badge_settings);

#define DEFAULT_BRIGHTNESS 30
#define SAVE_DELAY K_SECONDS(5)
/* large enough for all keys at their longest */
#define FILE_MAX 320

BUILD_ASSERT(sizeof(MEDIA_ROOT "/") - 1 + BADGE_PATH_MAX < MEDIA_PATH_MAX,
	     "a default file's full path has to fit MEDIA_PATH_MAX");

/* modes up to v0.9, in their "boot" order */
static const char *const legacy_dirs[] = {"png", "gif", "lua"};

static struct badge_settings settings = {
	.brightness = DEFAULT_BRIGHTNESS,
	.charging_led = true,
};
K_MUTEX_DEFINE(settings_lock);

static void save(struct k_work *work);
K_WORK_DELAYABLE_DEFINE(save_work, save);

bool badge_name_valid(const char *name, size_t len)
{
	if (len > BADGE_NAME_MAX || (len && (name[0] == ' ' || name[len - 1] == ' '))) {
		return false;
	}
	for (size_t i = 0; i < len; i++) {
		if (name[i] < 0x20 || name[i] > 0x7e || name[i] == '"' || name[i] == '\\') {
			return false;
		}
	}
	return true;
}

bool badge_path_valid(const char *path, size_t len)
{
	if (len > BADGE_PATH_MAX) {
		return false;
	}
	for (size_t i = 0; i < len; i++) {
		bool part_start = i == 0 || path[i - 1] == '/';
		if ((uint8_t)path[i] < 0x20 || path[i] == 0x7f ||
		    (part_start && (path[i] == '/' || path[i] == '.'))) {
			return false;
		}
	}
	return len == 0 || path[len - 1] != '/';
}

static void copy_string(char *out, size_t size, const char *value, size_t len)
{
	len = MIN(len, size - 1);
	memcpy(out, value, len);
	out[len] = '\0';
}

static void save(struct k_work *work)
{
	uint8_t buf[FILE_MAX];
	struct badge_settings s;

	ARG_UNUSED(work);
	badge_settings_get(&s);

	ZCBOR_STATE_E(zse, 1, buf, sizeof(buf), 1);
	bool ok = zcbor_map_start_encode(zse, 6) &&
		  zcbor_tstr_put_lit(zse, "brightness") && zcbor_uint32_put(zse, s.brightness) &&
		  zcbor_tstr_put_lit(zse, "name") && zcbor_tstr_put_term(zse, s.name, sizeof(s.name)) &&
		  zcbor_tstr_put_lit(zse, "default_file") &&
		  zcbor_tstr_put_term(zse, s.default_file, sizeof(s.default_file)) &&
#ifdef CONFIG_BADGE_ACCEL
		  zcbor_tstr_put_lit(zse, "accel") &&
		  zcbor_bstr_encode_ptr(zse, (const char *)s.accel, sizeof(s.accel)) &&
#endif
#ifdef CONFIG_BADGE_FUEL_GAUGE
		  zcbor_tstr_put_lit(zse, "fast_charging") && zcbor_bool_put(zse, s.fast_charging) &&
		  zcbor_tstr_put_lit(zse, "charging_led") && zcbor_bool_put(zse, s.charging_led) &&
#endif
		  zcbor_map_end_encode(zse, 6);
	if (!ok) {
		LOG_ERR("Could not encode the settings");
		return;
	}

	int rc = file_write_replace(SETTINGS_PATH, MEDIA_ROOT "/.settings.tmp", buf, zse->payload - buf);
	if (rc) {
		LOG_ERR("Could not save the settings: %d", rc);
	} else {
		LOG_INF("Settings saved");
	}
}

static void changed(void)
{
	k_work_reschedule(&save_work, SAVE_DELAY);
}

static ssize_t read_file(const char *path, void *buf, size_t len)
{
	struct fs_file_t file;

	fs_file_t_init(&file);
	int rc = fs_open(&file, path, FS_O_READ);
	if (rc < 0) {
		return rc;
	}
	ssize_t got = fs_read(&file, buf, len);
	fs_close(&file);
	return got;
}

static int load_cbor(void)
{
	uint8_t buf[FILE_MAX];
	ssize_t len = read_file(SETTINGS_PATH, buf, sizeof(buf));
	uint32_t brightness = settings.brightness;
	struct zcbor_string name = { 0 };
	struct zcbor_string file = { 0 };
	struct zcbor_string boot = { 0 };
	struct zcbor_string legacy[ARRAY_SIZE(legacy_dirs)] = { 0 };
	struct zcbor_string accel = { 0 };
	bool fast_charging = settings.fast_charging;
	bool charging_led = settings.charging_led;
	size_t decoded;

	if (len < 0) {
		return len;
	}

	ZCBOR_STATE_D(zsd, 2, buf, len, 1, 0);
	struct zcbor_map_decode_key_val fields[] = {
		ZCBOR_MAP_DECODE_KEY_DECODER("brightness", zcbor_uint32_decode, &brightness),
		ZCBOR_MAP_DECODE_KEY_DECODER("name", zcbor_tstr_decode, &name),
		ZCBOR_MAP_DECODE_KEY_DECODER("default_file", zcbor_tstr_decode, &file),
		ZCBOR_MAP_DECODE_KEY_DECODER("boot", zcbor_tstr_decode, &boot),
		/* in legacy_dirs order */
		ZCBOR_MAP_DECODE_KEY_DECODER("default_png", zcbor_tstr_decode, &legacy[0]),
		ZCBOR_MAP_DECODE_KEY_DECODER("default_gif", zcbor_tstr_decode, &legacy[1]),
		ZCBOR_MAP_DECODE_KEY_DECODER("default_lua", zcbor_tstr_decode, &legacy[2]),
		ZCBOR_MAP_DECODE_KEY_DECODER("accel", zcbor_bstr_decode, &accel),
		ZCBOR_MAP_DECODE_KEY_DECODER("fast_charging", zcbor_bool_decode, &fast_charging),
		ZCBOR_MAP_DECODE_KEY_DECODER("charging_led", zcbor_bool_decode, &charging_led),
	};
	if (zcbor_map_decode_bulk(zsd, fields, ARRAY_SIZE(fields), &decoded)) {
		return -EINVAL;
	}

	if (brightness <= 100) {
		settings.brightness = brightness;
	}
	if (name.value && badge_name_valid(name.value, name.len)) {
		copy_string(settings.name, sizeof(settings.name), name.value, name.len);
	}
	if (!file.value) {
		/* convert settings from v0.9 or older */
		for (size_t i = 0; i < ARRAY_SIZE(legacy_dirs); i++) {
			if (boot.len == strlen(legacy_dirs[i]) &&
			    memcmp(boot.value, legacy_dirs[i], boot.len) == 0) {
				file = legacy[i];
			}
		}
		if (!boot.value) {
			file = legacy[0];
		}
	}
	if (file.value && badge_path_valid(file.value, file.len)) {
		copy_string(settings.default_file, sizeof(settings.default_file), file.value, file.len);
	}
	/* newer firmware may have saved more settings */
	accel.len = MIN(accel.len, ACCEL_PARAMS);
	if (accel.value && badge_accel_valid(accel.value, accel.len)) {
		memcpy(settings.accel, accel.value, accel.len);
	}
	settings.fast_charging = fast_charging;
	settings.charging_led = charging_led;
	return 0;
}

#ifdef CONFIG_BADGE_ACCEL

bool badge_accel_valid(const uint8_t *values, size_t len)
{
	if (len > ACCEL_PARAMS) {
		return false;
	}
	for (size_t i = 0; i < len; i++) {
		if (values[i] < accel_param_ranges[i].min || values[i] > accel_param_ranges[i].max) {
			return false;
		}
	}
	return true;
}

static void accel_defaults(uint8_t *values)
{
	for (size_t i = 0; i < ACCEL_PARAMS; i++) {
		values[i] = accel_param_ranges[i].def;
	}
}

int badge_settings_set_accel(const uint8_t *values, size_t len)
{
	uint8_t now[ACCEL_PARAMS];

	if (!badge_accel_valid(values, len)) {
		return -EINVAL;
	}
	k_mutex_lock(&settings_lock, K_FOREVER);
	if (len == 0) {
		accel_defaults(settings.accel);
	} else {
		memcpy(settings.accel, values, len);
	}
	memcpy(now, settings.accel, sizeof(now));
	k_mutex_unlock(&settings_lock);
	changed();
	accel_configure(now);
	return 0;
}

#else

bool badge_accel_valid(const uint8_t *values, size_t len)
{
	ARG_UNUSED(values);
	return len == 0;
}

static void accel_defaults(uint8_t *values)
{
	ARG_UNUSED(values);
}

int badge_settings_set_accel(const uint8_t *values, size_t len)
{
	ARG_UNUSED(values);
	ARG_UNUSED(len);
	return -ENOTSUP;
}

#endif

#ifdef CONFIG_BADGE_FUEL_GAUGE

static void apply_fast_charging(void)
{
	int rc = battery_set_fast_charging(settings.fast_charging);

	if (rc) {
		LOG_ERR("Could not set the charge current: %d", rc);
	}
}

static void apply_charging_led(void)
{
	int rc = battery_set_charging_led(settings.charging_led);

	if (rc) {
		LOG_ERR("Could not set the charging LED: %d", rc);
	}
}

int badge_settings_set_fast_charging(bool fast)
{
	if (settings.fast_charging != fast) {
		settings.fast_charging = fast;
		changed();
		apply_fast_charging();
	}
	return 0;
}

int badge_settings_set_charging_led(bool on)
{
	if (settings.charging_led != on) {
		settings.charging_led = on;
		changed();
		apply_charging_led();
	}
	return 0;
}

#else

static void apply_fast_charging(void)
{
}

static void apply_charging_led(void)
{
}

int badge_settings_set_fast_charging(bool fast)
{
	ARG_UNUSED(fast);
	return -ENOTSUP;
}

int badge_settings_set_charging_led(bool on)
{
	ARG_UNUSED(on);
	return -ENOTSUP;
}

#endif

void badge_settings_load_charging(void)
{
	load_cbor();
	apply_charging_led();
	apply_fast_charging();
}

void badge_settings_load(void)
{
	accel_defaults(settings.accel);
	int rc = load_cbor();

	accel_configure(settings.accel);
	apply_charging_led();
	apply_fast_charging();
	if (rc == 0) {
		LOG_INF("Settings loaded");
	} else {
		LOG_WRN("No settings, using the defaults");
	}
	LOG_INF("Brightness %u%%, name \"%s\", default file \"%s\"", settings.brightness,
		settings.name, settings.default_file);
}

void badge_settings_flush(void)
{
	struct k_work_sync sync;

	k_work_flush_delayable(&save_work, &sync);
}

void badge_settings_get(struct badge_settings *out)
{
	k_mutex_lock(&settings_lock, K_FOREVER);
	*out = settings;
	k_mutex_unlock(&settings_lock);
}

uint8_t badge_settings_brightness(void)
{
	return settings.brightness;
}

int badge_settings_set_brightness(uint32_t percent)
{
	if (percent > 100) {
		return -EINVAL;
	}
	if (settings.brightness != percent) {
		settings.brightness = percent;
		changed();
	}
	display_brightness_changed();
	return 0;
}

int badge_settings_set_name(const char *name, size_t len)
{
	if (!badge_name_valid(name, len)) {
		return -EINVAL;
	}
	k_mutex_lock(&settings_lock, K_FOREVER);
	bool same = strlen(settings.name) == len && memcmp(settings.name, name, len) == 0;
	if (!same) {
		memcpy(settings.name, name, len);
		settings.name[len] = '\0';
	}
	k_mutex_unlock(&settings_lock);
	if (!same) {
		changed();
		bluetooth_name_changed();
	}
	return 0;
}

int badge_settings_set_default(const char *path, size_t len)
{
	if (!badge_path_valid(path, len)) {
		return -EINVAL;
	}
	k_mutex_lock(&settings_lock, K_FOREVER);
	char *current = settings.default_file;
	bool same = strlen(current) == len && memcmp(current, path, len) == 0;
	if (!same) {
		copy_string(current, sizeof(settings.default_file), path, len);
	}
	k_mutex_unlock(&settings_lock);
	if (!same) {
		changed();
	}
	return 0;
}

void badge_settings_default(char *out, size_t len)
{
	k_mutex_lock(&settings_lock, K_FOREVER);
	strncpy(out, settings.default_file, len - 1);
	out[len - 1] = '\0';
	k_mutex_unlock(&settings_lock);
}

void badge_settings_path_moved(const char *from, const char *to)
{
	size_t from_len = strlen(from);
	char *path = settings.default_file;
	bool any = false;

	k_mutex_lock(&settings_lock, K_FOREVER);
	/* the file itself or one inside the folder */
	if (path[0] && !strncmp(path, from, from_len) && (!path[from_len] || path[from_len] == '/')) {
		char moved[BADGE_PATH_MAX + 1];
		int n = to ? snprintf(moved, sizeof(moved), "%s%s", to, &path[from_len]) : 0;
		if (!to || n >= (int)sizeof(moved)) {
			/* deleted or the new path is too long */
			path[0] = '\0';
		} else {
			strcpy(path, moved);
		}
		any = true;
	}
	k_mutex_unlock(&settings_lock);
	if (any) {
		changed();
	}
}
