/*
 * Settings storage. The file is a CBOR map:
 *   {"brightness": 0..100, "name": tstr, "default_file": tstr, "accel": bstr,
 *    "beat": bstr, "fast_charging": bool, "charging_led": bool, "chaos_comm": bool,
 *    "receive_scripts": bool, "blocked_scripts": [[name tstr, SHA-256 bstr], ...]}
 * Unknown keys are skipped and missing ones keep their default.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/fs/fs.h>
#include <zephyr/logging/log.h>

#include <zcbor_decode.h>
#include <zcbor_encode.h>
#include <mgmt/mcumgr/util/zcbor_bulk.h>

#include "badge_settings.h"
#include "battery.h"
#include "chaos_comm.h"
#include "media_files.h"

LOG_MODULE_REGISTER(badge_settings);

#define DEFAULT_BRIGHTNESS 30
#define SAVE_DELAY K_SECONDS(5)
/* large enough for all keys at their longest */
#define FILE_MAX (320 + (IS_ENABLED(CONFIG_BADGE_CHAOS_COMM) ? 40 + BLOCKED_SCRIPTS_MAX * 91 : 0))

BUILD_ASSERT(sizeof(MEDIA_ROOT "/") - 1 + BADGE_PATH_MAX < MEDIA_PATH_MAX,
	     "a default file's full path has to fit MEDIA_PATH_MAX");

static struct badge_settings settings = {
	.brightness = DEFAULT_BRIGHTNESS,
	.charging_led = true,
	.chaos_comm = true,
	.receive_scripts = true,
};
#ifdef CONFIG_BADGE_CHAOS_COMM
/* oldest first */
static struct blocked_script blocked[BLOCKED_SCRIPTS_MAX];
static size_t blocked_count;
#endif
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

bool badge_script_name_valid(const char *name, size_t len)
{
	return len > 0 && len <= SCRIPT_NAME_MAX && badge_path_valid(name, len) &&
	       !memchr(name, '/', len);
}

static void copy_string(char *out, size_t size, const char *value, size_t len)
{
	len = MIN(len, size - 1);
	memcpy(out, value, len);
	out[len] = '\0';
}

#ifdef CONFIG_BADGE_CHAOS_COMM

static bool encode_blocked(zcbor_state_t *zse)
{
	k_mutex_lock(&settings_lock, K_FOREVER);
	bool ok = zcbor_list_start_encode(zse, BLOCKED_SCRIPTS_MAX);

	for (size_t i = 0; ok && i < blocked_count; i++) {
		ok = zcbor_list_start_encode(zse, 2) &&
		     zcbor_tstr_put_term(zse, blocked[i].name, sizeof(blocked[i].name)) &&
		     zcbor_bstr_encode_ptr(zse, (const char *)blocked[i].hash, SCRIPT_HASH_LEN) &&
		     zcbor_list_end_encode(zse, 2);
	}
	ok = ok && zcbor_list_end_encode(zse, BLOCKED_SCRIPTS_MAX);
	k_mutex_unlock(&settings_lock);
	return ok;
}

static bool decode_blocked(zcbor_state_t *zsd, void *unused)
{
	struct zcbor_string name;
	struct zcbor_string hash;

	ARG_UNUSED(unused);
	blocked_count = 0;
	if (!zcbor_list_start_decode(zsd)) {
		return false;
	}
	while (!zcbor_array_at_end(zsd)) {
		if (!zcbor_list_start_decode(zsd) || !zcbor_tstr_decode(zsd, &name) ||
		    !zcbor_bstr_decode(zsd, &hash) || !zcbor_list_end_decode(zsd)) {
			return false;
		}
		if (blocked_count < ARRAY_SIZE(blocked) && hash.len == SCRIPT_HASH_LEN &&
		    badge_script_name_valid(name.value, name.len)) {
			struct blocked_script *script = &blocked[blocked_count++];

			copy_string(script->name, sizeof(script->name), name.value, name.len);
			memcpy(script->hash, hash.value, SCRIPT_HASH_LEN);
		}
	}
	return zcbor_list_end_decode(zsd);
}

#endif

static void save(struct k_work *work)
{
	uint8_t buf[FILE_MAX];
	struct badge_settings s;

	ARG_UNUSED(work);
	badge_settings_get(&s);

	ZCBOR_STATE_E(zse, 3, buf, sizeof(buf), 1);
	bool ok = zcbor_map_start_encode(zse, 10) &&
		  zcbor_tstr_put_lit(zse, "brightness") && zcbor_uint32_put(zse, s.brightness) &&
		  zcbor_tstr_put_lit(zse, "name") && zcbor_tstr_put_term(zse, s.name, sizeof(s.name)) &&
		  zcbor_tstr_put_lit(zse, "default_file") &&
		  zcbor_tstr_put_term(zse, s.default_file, sizeof(s.default_file)) &&
#ifdef CONFIG_BADGE_ACCEL
		  zcbor_tstr_put_lit(zse, "accel") &&
		  zcbor_bstr_encode_ptr(zse, (const char *)s.accel, sizeof(s.accel)) &&
		  zcbor_tstr_put_lit(zse, "beat") &&
		  zcbor_bstr_encode_ptr(zse, (const char *)s.beat, sizeof(s.beat)) &&
#endif
#ifdef CONFIG_BADGE_FUEL_GAUGE
		  zcbor_tstr_put_lit(zse, "fast_charging") && zcbor_bool_put(zse, s.fast_charging) &&
		  zcbor_tstr_put_lit(zse, "charging_led") && zcbor_bool_put(zse, s.charging_led) &&
#endif
#ifdef CONFIG_BADGE_CHAOS_COMM
		  zcbor_tstr_put_lit(zse, "chaos_comm") && zcbor_bool_put(zse, s.chaos_comm) &&
		  zcbor_tstr_put_lit(zse, "receive_scripts") &&
		  zcbor_bool_put(zse, s.receive_scripts) &&
		  zcbor_tstr_put_lit(zse, "blocked_scripts") && encode_blocked(zse) &&
#endif
		  zcbor_map_end_encode(zse, 10);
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
	struct zcbor_string accel = { 0 };
	struct zcbor_string beat = { 0 };
	bool fast_charging = settings.fast_charging;
	bool charging_led = settings.charging_led;
	bool chaos_comm = settings.chaos_comm;
	bool receive_scripts = settings.receive_scripts;
	size_t decoded;

	if (len < 0) {
		return len;
	}

	ZCBOR_STATE_D(zsd, 4, buf, len, 1, 0);
	struct zcbor_map_decode_key_val fields[] = {
		ZCBOR_MAP_DECODE_KEY_DECODER("brightness", zcbor_uint32_decode, &brightness),
		ZCBOR_MAP_DECODE_KEY_DECODER("name", zcbor_tstr_decode, &name),
		ZCBOR_MAP_DECODE_KEY_DECODER("default_file", zcbor_tstr_decode, &file),
		ZCBOR_MAP_DECODE_KEY_DECODER("accel", zcbor_bstr_decode, &accel),
		ZCBOR_MAP_DECODE_KEY_DECODER("beat", zcbor_bstr_decode, &beat),
		ZCBOR_MAP_DECODE_KEY_DECODER("fast_charging", zcbor_bool_decode, &fast_charging),
		ZCBOR_MAP_DECODE_KEY_DECODER("charging_led", zcbor_bool_decode, &charging_led),
		ZCBOR_MAP_DECODE_KEY_DECODER("chaos_comm", zcbor_bool_decode, &chaos_comm),
		ZCBOR_MAP_DECODE_KEY_DECODER("receive_scripts", zcbor_bool_decode,
					     &receive_scripts),
#ifdef CONFIG_BADGE_CHAOS_COMM
		ZCBOR_MAP_DECODE_KEY_DECODER("blocked_scripts", decode_blocked, NULL),
#endif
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
	if (file.value && badge_path_valid(file.value, file.len)) {
		copy_string(settings.default_file, sizeof(settings.default_file), file.value, file.len);
	}
	/* newer firmware may have saved more settings */
	accel.len = MIN(accel.len, ACCEL_PARAMS);
	if (accel.value && badge_accel_valid(accel.value, accel.len)) {
		memcpy(settings.accel, accel.value, accel.len);
	}
	beat.len = MIN(beat.len, BEAT_PARAMS);
	if (beat.value && badge_beat_valid(beat.value, beat.len)) {
		memcpy(settings.beat, beat.value, beat.len);
	}
	settings.fast_charging = fast_charging;
	settings.charging_led = charging_led;
	settings.chaos_comm = chaos_comm;
	settings.receive_scripts = receive_scripts;
	return 0;
}

#ifdef CONFIG_BADGE_ACCEL

static bool params_valid(const struct param_range *ranges, size_t count, const uint8_t *values,
			 size_t len)
{
	if (len > count) {
		return false;
	}
	for (size_t i = 0; i < len; i++) {
		if (values[i] < ranges[i].min || values[i] > ranges[i].max) {
			return false;
		}
	}
	return true;
}

static void params_default(const struct param_range *ranges, size_t count, uint8_t *values)
{
	for (size_t i = 0; i < count; i++) {
		values[i] = ranges[i].def;
	}
}

/* The first values, or all defaults if len is 0. Copies the result to now. */
static void params_set(const struct param_range *ranges, size_t count, uint8_t *params,
		       const uint8_t *values, size_t len, uint8_t *now)
{
	k_mutex_lock(&settings_lock, K_FOREVER);
	if (len == 0) {
		params_default(ranges, count, params);
	} else {
		memcpy(params, values, len);
	}
	memcpy(now, params, count);
	k_mutex_unlock(&settings_lock);
	changed();
}

bool badge_accel_valid(const uint8_t *values, size_t len)
{
	return params_valid(accel_param_ranges, ACCEL_PARAMS, values, len);
}

int badge_settings_set_accel(const uint8_t *values, size_t len)
{
	uint8_t now[ACCEL_PARAMS];

	if (!badge_accel_valid(values, len)) {
		return -EINVAL;
	}
	params_set(accel_param_ranges, ACCEL_PARAMS, settings.accel, values, len, now);
	accel_configure(now);
	return 0;
}

bool badge_beat_valid(const uint8_t *values, size_t len)
{
	return params_valid(beat_param_ranges, BEAT_PARAMS, values, len);
}

int badge_settings_set_beat(const uint8_t *values, size_t len)
{
	uint8_t now[BEAT_PARAMS];

	if (!badge_beat_valid(values, len)) {
		return -EINVAL;
	}
	params_set(beat_param_ranges, BEAT_PARAMS, settings.beat, values, len, now);
	beat_configure(now);
	return 0;
}

static void default_params(void)
{
	params_default(accel_param_ranges, ACCEL_PARAMS, settings.accel);
	params_default(beat_param_ranges, BEAT_PARAMS, settings.beat);
}

static void apply_params(void)
{
	accel_configure(settings.accel);
	beat_configure(settings.beat);
}

#else

bool badge_accel_valid(const uint8_t *values, size_t len)
{
	ARG_UNUSED(values);
	return len == 0;
}

int badge_settings_set_accel(const uint8_t *values, size_t len)
{
	ARG_UNUSED(values);
	ARG_UNUSED(len);
	return -ENOTSUP;
}

bool badge_beat_valid(const uint8_t *values, size_t len)
{
	ARG_UNUSED(values);
	return len == 0;
}

int badge_settings_set_beat(const uint8_t *values, size_t len)
{
	ARG_UNUSED(values);
	ARG_UNUSED(len);
	return -ENOTSUP;
}

static void default_params(void)
{
}

static void apply_params(void)
{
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
	default_params();
	int rc = load_cbor();

	apply_params();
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

bool badge_settings_chaos_comm(void)
{
	return settings.chaos_comm;
}

int badge_settings_set_chaos_comm(bool on)
{
	if (!IS_ENABLED(CONFIG_BADGE_CHAOS_COMM)) {
		return -ENOTSUP;
	}
	if (settings.chaos_comm != on) {
		settings.chaos_comm = on;
		changed();
		chaos_comm_update();
	}
	return 0;
}

#ifdef CONFIG_BADGE_CHAOS_COMM

bool badge_settings_receive_scripts(void)
{
	return settings.receive_scripts;
}

int badge_settings_set_receive_scripts(bool on)
{
	if (settings.receive_scripts != on) {
		settings.receive_scripts = on;
		changed();
		chaos_comm_update();
	}
	return 0;
}

/* Returns blocked_count if it is not there */
static size_t find_blocked(const uint8_t *hash)
{
	size_t i = 0;

	while (i < blocked_count && memcmp(blocked[i].hash, hash, SCRIPT_HASH_LEN) != 0) {
		i++;
	}
	return i;
}

static void remove_blocked(size_t index)
{
	blocked_count--;
	memmove(&blocked[index], &blocked[index + 1],
		(blocked_count - index) * sizeof(blocked[0]));
}

bool badge_settings_script_blocked(const uint8_t *hash)
{
	k_mutex_lock(&settings_lock, K_FOREVER);
	bool found = find_blocked(hash) < blocked_count;

	k_mutex_unlock(&settings_lock);
	return found;
}

int badge_settings_block_script(const char *name, size_t len, const uint8_t *hash)
{
	if (!badge_script_name_valid(name, len)) {
		return -EINVAL;
	}
	k_mutex_lock(&settings_lock, K_FOREVER);
	size_t i = find_blocked(hash);

	if (i < blocked_count) {
		remove_blocked(i);
	} else if (blocked_count == ARRAY_SIZE(blocked)) {
		remove_blocked(0);
	}
	struct blocked_script *script = &blocked[blocked_count++];

	copy_string(script->name, sizeof(script->name), name, len);
	memcpy(script->hash, hash, SCRIPT_HASH_LEN);
	k_mutex_unlock(&settings_lock);
	changed();
	return 0;
}

int badge_settings_unblock_script(const uint8_t *hash)
{
	k_mutex_lock(&settings_lock, K_FOREVER);
	size_t i = find_blocked(hash);
	bool found = i < blocked_count;

	if (found) {
		remove_blocked(i);
	}
	k_mutex_unlock(&settings_lock);
	if (!found) {
		return -ENOENT;
	}
	changed();
	return 0;
}

bool badge_settings_blocked_script(size_t index, struct blocked_script *out)
{
	k_mutex_lock(&settings_lock, K_FOREVER);
	bool found = index < blocked_count;

	if (found) {
		*out = blocked[index];
	}
	k_mutex_unlock(&settings_lock);
	return found;
}

#endif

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
