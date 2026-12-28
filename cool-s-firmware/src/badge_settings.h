/* The badge's settings, saved to SETTINGS_PATH a few seconds after a change */
#ifndef BADGE_SETTINGS_H
#define BADGE_SETTINGS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "accel.h"
#include "beat.h"
#include "script.h"

#define SETTINGS_PATH "/lfs1/settings.cbor"

/* The iPixel app and the web UI only find names starting with this */
#define BADGE_NAME_PREFIX "LED_BLE_"
/* limited by the 31 byte advertising packet */
#define BADGE_NAME_MAX 18
/* relative to MEDIA_ROOT, has to fit MEDIA_PATH_MAX together with it */
#define BADGE_PATH_MAX 57
/* of a file in the py folder */
#define SCRIPT_NAME_MAX (BADGE_PATH_MAX - 3)

#define BLOCKED_SCRIPTS_MAX 10

struct badge_settings {
	uint8_t brightness; /* percent */
	char name[BADGE_NAME_MAX + 1]; /* after BADGE_NAME_PREFIX, "" for the default */
	/* "" for the first file there is */
	char default_file[BADGE_PATH_MAX + 1];
	/* event settings, see accel.h (rev2 only) */
	uint8_t accel[ACCEL_PARAMS];
	/* beat detection, see beat.h (rev2 only) */
	uint8_t beat[BEAT_PARAMS];
	/* rev2 only */
	bool fast_charging;
	bool charging_led;
	/* not on two-slot rev1 */
	bool chaos_comm;
	bool receive_scripts;
};

struct blocked_script {
	char name[SCRIPT_NAME_MAX + 1];
	uint8_t hash[SCRIPT_HASH_LEN]; /* SHA-256 of the file */
};

/* Call once storage is mounted */
void badge_settings_load(void);

/* Applies only the charging settings, for when the badge turns off again right away */
void badge_settings_load_charging(void);

/* Saves pending changes */
void badge_settings_flush(void);

void badge_settings_get(struct badge_settings *out);

/* in percent */
uint8_t badge_settings_brightness(void);

/* Printable ASCII without quotes or backslashes, no spaces at either end. "" is valid. */
bool badge_name_valid(const char *name, size_t len);

/* Relative to the root, without hidden files. "" is valid. */
bool badge_path_valid(const char *path, size_t len);

/* Return -EINVAL for invalid values */
int badge_settings_set_brightness(uint32_t percent);
int badge_settings_set_name(const char *name, size_t len);
int badge_settings_set_default(const char *path, size_t len);

/*
 * Fewer than ACCEL_PARAMS or BEAT_PARAMS values change only the first ones, none
 * resets all to their defaults. Setting them returns -ENOTSUP without an accelerometer.
 */
bool badge_accel_valid(const uint8_t *values, size_t len);
int badge_settings_set_accel(const uint8_t *values, size_t len);
bool badge_beat_valid(const uint8_t *values, size_t len);
int badge_settings_set_beat(const uint8_t *values, size_t len);

/* Return -ENOTSUP on rev1 */
int badge_settings_set_fast_charging(bool fast);
int badge_settings_set_charging_led(bool on);

/* Cool Chaos Communication, see chaos_comm.h */
bool badge_settings_chaos_comm(void);
/* Returns -ENOTSUP on two-slot rev1 */
int badge_settings_set_chaos_comm(bool on);

/* Whether to take scripts from nearby badges, see script_share.h */
bool badge_settings_receive_scripts(void);
int badge_settings_set_receive_scripts(bool on);

/* A file name without a path */
bool badge_script_name_valid(const char *name, size_t len);

/*
 * The scripts never taken from other badges, only the hash counts. A new one
 * replaces the oldest if there are BLOCKED_SCRIPTS_MAX.
 */
bool badge_settings_script_blocked(const uint8_t *hash);
int badge_settings_block_script(const char *name, size_t len, const uint8_t *hash);
/* Returns -ENOENT if it is not blocked */
int badge_settings_unblock_script(const uint8_t *hash);
/* False after the last one */
bool badge_settings_blocked_script(size_t index, struct blocked_script *out);

/* "" for none */
void badge_settings_default(char *out, size_t len);

/* Updates the default file after a rename, or a deletion if to is NULL */
void badge_settings_path_moved(const char *from, const char *to);

/* Implemented in main.c */
void display_brightness_changed(void);
void bluetooth_name_changed(void);
/* The default name after BADGE_NAME_PREFIX */
void bluetooth_default_name(char *out, size_t len);

#endif
