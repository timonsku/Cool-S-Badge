/*
 * Runs scripts for LED animations, one at a time, in a low priority thread. The
 * main loop displays their frames, see script_frame().
 */
#ifndef SCRIPT_H
#define SCRIPT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <zephyr/drivers/led_strip.h>
#include <zephyr/kernel.h>

#include "accel.h"

#define SCRIPT_LEDS DT_PROP(DT_ALIAS(led_strip), chain_length)
#define SCRIPT_HASH_LEN 32

struct script_engine {
	const char *name;
	/* Runs the script at path until it ends. Calls script_loaded() once it compiled. */
	void (*run)(const char *path);
};

/* see docs/LUA.md */
extern const struct script_engine lua_engine;
/* see docs/PYTHON.md */
extern const struct script_engine python_engine;

/*
 * Stops the running script and starts the one at path. Returns once it
 * compiled, or a negative errno.
 */
int script_start(const struct script_engine *engine, const char *path);

/* The same for a Python script in memory, which is copied. name appears as its path. */
int script_start_data(const char *name, const uint8_t *data, size_t len);

/* The copy, NULL if the script comes from a file. Valid until the next start. */
const uint8_t *script_data(size_t *len);

/* After saving the copy, path is where it is now */
void script_saved(const char *path);

/* Whether the Python script last started, and not stopped since, has this SHA-256 */
bool script_is(const uint8_t *hash);

/* Stops the running script and waits for it to end */
void script_stop(void);

/* The buttons available to scripts */
enum script_button {
	SCRIPT_BUTTON_LEFT,
	SCRIPT_BUTTON_RIGHT,
};

/* Passes a button change to the script's input() */
void script_input(enum script_button button, bool pressed);

/* Passes an accelerometer event to the script's motion() */
void script_motion(enum accel_event event, uint8_t detail);

/* Passes a beat to the script, bpm is 0 if the tempo is not known */
void script_beat(float bpm);

/* Microseconds from script_beat() until the LEDs usually change */
uint32_t script_beat_delay(void);

/* Ends the script's script_wait() early */
void script_wake(void);

/*
 * Copies the latest frame into out, false if there is no new one. Waits before,
 * unless there is one for a beat.
 */
bool script_frame(struct led_rgb *out, size_t n, k_timeout_t wait);

/* The LEDs show that frame now */
void script_frame_shown(void);

/* Returns whether a script runs, with the last script's path and its error or "" */
bool script_status(char *path, size_t path_len, char *error, size_t error_len);

/* Implemented in main.c, runs a script from one of the script folders */
int display_run_script(const char *dir, const char *name);

/* ---- for the engines, in the script's thread only ---- */

#define SCRIPT_DEFAULT_FPS 50
#define SCRIPT_MAX_FPS 100

/* memory for the engine, uninitialised. script_data() is at its end. */
extern uint8_t script_heap[];
extern const size_t script_heap_size;

/* the picture the script draws on */
extern struct led_rgb script_canvas[SCRIPT_LEDS];

/* LED positions, x and y scaled to 0..255 */
extern const uint8_t script_led_position[SCRIPT_LEDS][2];

static const struct {
	const char *name;
	uint32_t value;
} script_colors[] = {
	{"BLACK", 0x000000}, {"WHITE", 0xffffff}, {"RED", 0xff0000},
	{"GREEN", 0x00ff00}, {"BLUE", 0x0000ff}, {"YELLOW", 0xffff00},
	{"CYAN", 0x00ffff}, {"MAGENTA", 0xff00ff}, {"ORANGE", 0xff6000},
	{"PURPLE", 0x8000ff}, {"PINK", 0xff2080},
};

/* Reports whether the script compiled, 0 or a negative errno */
void script_loaded(int result);

/* Whether the script has to end */
bool script_stopping(void);

/* Hash the script while reading it, for script_is() */
void script_hash_start(void);
void script_hash_add(const void *data, size_t len);
void script_hash_finish(void);

/* Reads the running script and its file name, -EFBIG if it is longer than max */
int script_copy(uint8_t *out, size_t max, size_t *len, char *name, size_t name_size);

/* Reads a whole script of at most max bytes. size returns its length, call with out NULL first. */
int script_read(const char *path, void *out, size_t max, size_t *size);

/* Logs and remembers an error, like "name.lua:12: ...", and shows it on the LEDs */
void script_failed(const char *what, const char *message);

/* Displays the canvas */
void script_show(void);

/* Milliseconds since the script started */
int64_t script_millis(void);

struct script_event {
	bool motion; /* for motion(), else for input() */
	const char *name; /* button or event */
	const char *detail; /* of a motion event, NULL for none */
	bool pressed;
	float seconds; /* since the button's previous change */
};

/* Takes the next waiting event */
bool script_next_event(struct script_event *event);

/* Sleeps until the deadline (uptime in ms), an event or a stop. False if it has passed. */
bool script_wait(int64_t deadline);

/* sound() for scripts, listens until the script ends */
int script_sound(float *mg);

/* Finds the beat until the script ends */
void script_find_beat(void);

/* Takes the last beat, script_wait() ends early for it. bpm is 0 if the tempo is not known. */
bool script_next_beat(float *bpm);

/* How far it is from the last beat to the next, 0 to 1. Stays at 1 without a next one. */
float script_beat_phase(void);

/* ---- colours, packed as 0xRRGGBB ---- */

/* rounds and clamps to 0..255 */
uint8_t script_channel(float v);
uint32_t script_pack(struct led_rgb c);
struct led_rgb script_unpack(uint32_t c);
struct led_rgb script_hsv(float h, float s, float v);
struct led_rgb script_mix(struct led_rgb a, struct led_rgb b, float t);
struct led_rgb script_dim(struct led_rgb c, float f);

/* ---- shapes ---- */

float script_fract(float x);
float script_wave(float x);
float script_tri(float x);

/* ---- drawing on the canvas ---- */

void script_add(int led, struct led_rgb c);
void script_fill(struct led_rgb c);
void script_fade(float f);
void script_rotate(int n);

#endif
