/*
 * LED animations written in Lua, see docs/LUA.md for the script API.
 * Scripts run in a low priority thread with their own heap. The main loop
 * displays their frames, see lua_anim_frame().
 */
#ifndef LUA_ANIM_H
#define LUA_ANIM_H

#include <stdbool.h>
#include <stddef.h>
#include <zephyr/drivers/led_strip.h>

#include "accel.h"

/* limited by the Lua heap */
#define LUA_SCRIPT_MAX_SIZE (12 * 1024)

/*
 * Stops the running script and starts the one at path. Returns once it
 * compiled, or a negative errno.
 */
int lua_anim_start(const char *path);

/* Stops the running script and waits for it to end */
void lua_anim_stop(void);

/* The buttons available to scripts */
enum lua_button {
	LUA_BUTTON_LEFT,
	LUA_BUTTON_RIGHT,
};

/* Passes a button change to the script's input() */
void lua_anim_input(enum lua_button button, bool pressed);

/* Passes an accelerometer event to the script's motion() */
void lua_anim_motion(enum accel_event event, uint8_t detail);

/* Copies the latest frame into out, false if there is no new one */
bool lua_anim_frame(struct led_rgb *out, size_t n);

/* Returns whether a script runs, with the last script's path and its error or "" */
bool lua_anim_status(char *path, size_t path_len, char *error, size_t error_len);

/* Implemented in main.c, runs a script from the lua folder */
int display_run_script(const char *name);

#endif
