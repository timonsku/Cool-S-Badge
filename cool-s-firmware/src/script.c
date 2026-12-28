#include "script.h"

#include <errno.h>
#include <math.h>
#include <string.h>

#include <psa/crypto.h>
#include <zephyr/kernel.h>
#include <zephyr/fs/fs.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(script, LOG_LEVEL_INF);

#define HEAP_SIZE CONFIG_BADGE_SCRIPT_HEAP_SIZE
#ifdef CONFIG_BADGE_PYTHON
#define STACK_SIZE (16 * 1024)
#else
/* Lua's C recursion is limited by LUAI_MAXCCALLS (CMakeLists.txt) */
#define STACK_SIZE (10 * 1024)
#endif
#define PRIORITY K_LOWEST_APPLICATION_THREAD_PRIO
#define LOAD_TIMEOUT K_SECONDS(3)
#define STOP_TIMEOUT K_SECONDS(1)

/* from web/js/badge-layout.js */
const uint8_t script_led_position[][2] = {
	{244, 109}, {244, 92}, {244, 76}, {244, 61}, {244, 46}, {221, 30},
	{181, 15}, {119, 0}, {60, 15}, {23, 30}, {0, 45}, {0, 61},
	{0, 76}, {0, 92}, {28, 110}, {96, 125}, {164, 140}, {252, 156},
	{255, 175}, {255, 190}, {255, 207}, {253, 224}, {194, 241}, {126, 255},
	{65, 241}, {11, 224}, {6, 207}, {6, 190}, {6, 172}, {6, 157},
};
BUILD_ASSERT(ARRAY_SIZE(script_led_position) == SCRIPT_LEDS, "LED positions do not match the strip");

static K_THREAD_STACK_DEFINE(stack, STACK_SIZE);
static struct k_thread thread;
uint8_t script_heap[HEAP_SIZE] __aligned(16);
const size_t script_heap_size = HEAP_SIZE;

struct led_rgb script_canvas[SCRIPT_LEDS];
/* the last frame shown */
static struct led_rgb shown[SCRIPT_LEDS];
static bool shown_fresh;
static struct k_spinlock shown_lock;

static const struct script_engine *script_engine;
static char script_path[64];
/* of the script in memory, 0 for a file */
static size_t data_len;
static psa_hash_operation_t hashing;
static uint8_t script_hash[SCRIPT_HASH_LEN];
static bool script_hash_valid;
static char last_error[160];
static int load_result;
static int64_t started_at;
static enum accel_listen listening;
static atomic_t stop_requested;
static atomic_t running;

static K_SEM_DEFINE(start_sem, 0, 1);
static K_SEM_DEFINE(loaded_sem, 0, 1);
static K_SEM_DEFINE(idle_sem, 0, 1);
/* wakes script_wait() early */
static K_SEM_DEFINE(wake_sem, 0, 1);
/* a frame for a beat, others wait for the next look at them */
static K_SEM_DEFINE(beat_sem, 0, 1);

struct input_event_msg {
	uint32_t at; /* uptime in ms when it happened */
	uint8_t button; /* enum script_button */
	uint8_t pressed;
};
K_MSGQ_DEFINE(input_queue, sizeof(struct input_event_msg), 8, 4);
static const char *const button_names[] = {
	[SCRIPT_BUTTON_LEFT] = "left",
	[SCRIPT_BUTTON_RIGHT] = "right",
};
/* uptime in ms of each button's last change */
static uint32_t last_change[ARRAY_SIZE(button_names)];
struct motion_event_msg {
	uint8_t event; /* enum accel_event */
	uint8_t detail; /* enum accel_axis or enum accel_side */
};
K_MSGQ_DEFINE(motion_queue, sizeof(struct motion_event_msg), 8, 1);
static const char *const event_names[] = {
	[ACCEL_TAP] = "tap",
	[ACCEL_DOUBLE_TAP] = "double_tap",
	[ACCEL_FREEFALL] = "freefall",
	[ACCEL_JOLT] = "jolt",
	[ACCEL_STILL] = "still",
	[ACCEL_MOVING] = "moving",
	[ACCEL_ORIENTATION] = "orientation",
};
static const char *const axis_names[] = {
	[ACCEL_AXIS_X] = "x",
	[ACCEL_AXIS_Y] = "y",
	[ACCEL_AXIS_Z] = "z",
};
static const char *const side_names[] = {
	[ACCEL_SIDE_TOP] = "top",
	[ACCEL_SIDE_BOTTOM] = "bottom",
	[ACCEL_SIDE_LEFT] = "left",
	[ACCEL_SIDE_RIGHT] = "right",
	[ACCEL_SIDE_FRONT] = "front",
	[ACCEL_SIDE_BACK] = "back",
};

/* a single hit fades out this quickly, as if a beat came after it */
#define HIT_BPM 120
/* longer is not the script's reaction to the beat */
#define BEAT_DELAY_MAX_US 100000

/* under shown_lock, times are the uptime in ticks, 0 for none */
static struct {
	bool waiting;
	float bpm;
	int64_t at;
	/* the beat the script draws, and that the last frame shows */
	int64_t drawn;
	int64_t shown;
} beat;
static uint32_t beat_delay_us = 10000;

/* ---- for the engines ---- */

bool script_stopping(void)
{
	return atomic_get(&stop_requested);
}

void script_loaded(int result)
{
	load_result = result;
	k_sem_give(&loaded_sem);
	if (result == 0) {
		LOG_INF("Running %s", script_path);
	}
}

void script_hash_start(void)
{
	/* left over if the last script did not compile */
	(void)psa_hash_abort(&hashing);
	if (psa_crypto_init() == PSA_SUCCESS) {
		(void)psa_hash_setup(&hashing, PSA_ALG_SHA_256);
	}
}

void script_hash_add(const void *data, size_t len)
{
	(void)psa_hash_update(&hashing, data, len);
}

void script_hash_finish(void)
{
	uint8_t hash[SCRIPT_HASH_LEN];
	size_t len;

	if (psa_hash_finish(&hashing, hash, sizeof(hash), &len) != PSA_SUCCESS) {
		return;
	}
	k_spinlock_key_t key = k_spin_lock(&shown_lock);
	memcpy(script_hash, hash, sizeof(script_hash));
	script_hash_valid = true;
	k_spin_unlock(&shown_lock, key);
}

bool script_is(const uint8_t *hash)
{
	k_spinlock_key_t key = k_spin_lock(&shown_lock);
	bool same = script_hash_valid && memcmp(script_hash, hash, sizeof(script_hash)) == 0;
	k_spin_unlock(&shown_lock, key);
	return same;
}

const uint8_t *script_data(size_t *len)
{
	*len = data_len;
	return data_len ? &script_heap[HEAP_SIZE - data_len] : NULL;
}

void script_saved(const char *path)
{
	k_spinlock_key_t key = k_spin_lock(&shown_lock);
	strncpy(script_path, path, sizeof(script_path) - 1);
	k_spin_unlock(&shown_lock, key);
}

int script_copy(uint8_t *out, size_t max, size_t *len, char *name, size_t name_size)
{
	char path[sizeof(script_path)];
	const uint8_t *data = script_data(len);
	k_spinlock_key_t key = k_spin_lock(&shown_lock);
	strcpy(path, script_path);
	k_spin_unlock(&shown_lock, key);
	const char *slash = strrchr(path, '/');

	strncpy(name, slash ? slash + 1 : path, name_size - 1);
	name[name_size - 1] = '\0';
	if (!data) {
		return script_read(path, out, max, len);
	}
	if (*len > max) {
		return -EFBIG;
	}
	memcpy(out, data, *len);
	return 0;
}

int script_read(const char *path, void *out, size_t max, size_t *size)
{
	struct fs_dirent info;
	struct fs_file_t file;
	int rc = fs_stat(path, &info);

	if (rc < 0) {
		return rc;
	}
	if (info.type != FS_DIR_ENTRY_FILE || info.size == 0 || info.size > max) {
		return -EFBIG;
	}
	*size = info.size;
	if (!out) {
		return 0;
	}
	fs_file_t_init(&file);
	rc = fs_open(&file, path, FS_O_READ);
	if (rc < 0) {
		return rc;
	}
	ssize_t got = fs_read(&file, out, info.size);
	fs_close(&file);
	return got == (ssize_t)info.size ? 0 : got < 0 ? (int)got : -EIO;
}

void script_show(void)
{
	k_spinlock_key_t key = k_spin_lock(&shown_lock);
	memcpy(shown, script_canvas, sizeof(shown));
	shown_fresh = true;
	bool for_beat = beat.drawn != 0;

	if (for_beat) {
		beat.shown = beat.drawn;
		beat.drawn = 0;
	}
	k_spin_unlock(&shown_lock, key);
	if (for_beat) {
		k_sem_give(&beat_sem);
	}
}

void script_failed(const char *what, const char *message)
{
	LOG_ERR("%s %s: %s", script_engine->name, what, message);
	k_spinlock_key_t key = k_spin_lock(&shown_lock);
	strncpy(last_error, message, sizeof(last_error) - 1);
	last_error[sizeof(last_error) - 1] = '\0';
	k_spin_unlock(&shown_lock, key);
	/* every other LED red */
	for (int i = 0; i < SCRIPT_LEDS; i++) {
		script_canvas[i] = (struct led_rgb){.r = (i % 2) ? 0 : 255};
	}
	script_show();
}

int64_t script_millis(void)
{
	return k_uptime_get() - started_at;
}

bool script_next_event(struct script_event *event)
{
	struct input_event_msg input;
	struct motion_event_msg motion;

	*event = (struct script_event){0};
	if (k_msgq_get(&input_queue, &input, K_NO_WAIT) == 0) {
		/* handles the uptime wrapping around */
		int32_t ms = MAX((int32_t)(input.at - last_change[input.button]), 0);

		last_change[input.button] = input.at;
		event->name = button_names[input.button];
		event->pressed = input.pressed;
		event->seconds = ms / 1000.0f;
		return true;
	}
	if (k_msgq_get(&motion_queue, &motion, K_NO_WAIT) == 0) {
		event->motion = true;
		event->name = event_names[motion.event];
		if (motion.event == ACCEL_TAP || motion.event == ACCEL_DOUBLE_TAP) {
			event->detail = axis_names[motion.detail];
		} else if (motion.event == ACCEL_ORIENTATION) {
			event->detail = side_names[motion.detail];
		}
		return true;
	}
	return false;
}

bool script_wait(int64_t deadline)
{
	int64_t wait = deadline - k_uptime_get();

	if (wait <= 0) {
		return false;
	}
	k_sem_take(&wake_sem, K_MSEC(wait));
	return true;
}

static void listen(enum accel_listen what)
{
	if (what > listening) {
		listening = what;
		accel_listen(what);
	}
}

int script_sound(float *mg)
{
	listen(ACCEL_LISTEN_SOUND);
	return accel_sound(mg);
}

void script_find_beat(void)
{
	listen(ACCEL_LISTEN_BEAT);
}

bool script_next_beat(float *bpm)
{
	k_spinlock_key_t key = k_spin_lock(&shown_lock);
	bool waiting = beat.waiting;

	if (waiting) {
		beat.waiting = false;
		beat.drawn = beat.at;
		*bpm = beat.bpm;
	}
	k_spin_unlock(&shown_lock, key);
	return waiting;
}

float script_beat_phase(void)
{
	k_spinlock_key_t key = k_spin_lock(&shown_lock);
	int64_t at = beat.at;
	float bpm = beat.bpm > 0 ? beat.bpm : HIT_BPM;
	k_spin_unlock(&shown_lock, key);

	if (at == 0) {
		return 1;
	}
	/* the frame comes as late as the beat came early */
	float seconds = k_ticks_to_us_floor64(k_uptime_ticks() - at) / (float)USEC_PER_SEC;

	return MIN(seconds * bpm / 60, 1.f);
}

uint8_t script_channel(float v)
{
	return v <= 0 ? 0 : v >= 255 ? 255 : (uint8_t)(v + 0.5f);
}

uint32_t script_pack(struct led_rgb c)
{
	return ((uint32_t)c.r << 16) | ((uint32_t)c.g << 8) | c.b;
}

struct led_rgb script_unpack(uint32_t c)
{
	return (struct led_rgb){.r = (c >> 16) & 0xff, .g = (c >> 8) & 0xff, .b = c & 0xff};
}

struct led_rgb script_hsv(float h, float s, float v)
{
	h = script_fract(h) * 6;
	v *= 255;
	int sector = (int)h;
	float f = h - sector;
	float p = v * (1 - s);
	float q = v * (1 - s * f);
	float t = v * (1 - s * (1 - f));
	float r, g, b;

	switch (sector) {
	case 0: r = v; g = t; b = p; break;
	case 1: r = q; g = v; b = p; break;
	case 2: r = p; g = v; b = t; break;
	case 3: r = p; g = q; b = v; break;
	case 4: r = t; g = p; b = v; break;
	default: r = v; g = p; b = q; break;
	}
	return (struct led_rgb){
		.r = script_channel(r),
		.g = script_channel(g),
		.b = script_channel(b),
	};
}

struct led_rgb script_mix(struct led_rgb a, struct led_rgb b, float t)
{
	t = t < 0 ? 0 : t > 1 ? 1 : t;
	return (struct led_rgb){
		.r = script_channel(a.r + (b.r - a.r) * t),
		.g = script_channel(a.g + (b.g - a.g) * t),
		.b = script_channel(a.b + (b.b - a.b) * t),
	};
}

struct led_rgb script_dim(struct led_rgb c, float f)
{
	return (struct led_rgb){
		.r = script_channel(c.r * f),
		.g = script_channel(c.g * f),
		.b = script_channel(c.b * f),
	};
}

float script_fract(float x)
{
	return x - floorf(x);
}

float script_wave(float x)
{
	return 0.5f - 0.5f * cosf(script_fract(x) * 6.2831853f);
}

float script_tri(float x)
{
	x = script_fract(x);
	return x < 0.5f ? 2 * x : 2 - 2 * x;
}

void script_add(int led, struct led_rgb c)
{
	struct led_rgb *p = &script_canvas[led];

	p->r = MIN(p->r + c.r, 255);
	p->g = MIN(p->g + c.g, 255);
	p->b = MIN(p->b + c.b, 255);
}

void script_fill(struct led_rgb c)
{
	for (int i = 0; i < SCRIPT_LEDS; i++) {
		script_canvas[i] = c;
	}
}

void script_fade(float f)
{
	for (int i = 0; i < SCRIPT_LEDS; i++) {
		script_canvas[i] = script_dim(script_canvas[i], f);
	}
}

void script_rotate(int n)
{
	struct led_rgb copy[SCRIPT_LEDS];

	n %= SCRIPT_LEDS;
	if (n < 0) {
		n += SCRIPT_LEDS;
	}
	memcpy(copy, script_canvas, sizeof(copy));
	for (int i = 0; i < SCRIPT_LEDS; i++) {
		script_canvas[(i + n) % SCRIPT_LEDS] = copy[i];
	}
}

/* ---- for the rest of the firmware ---- */

static void thread_main(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	for (;;) {
		k_sem_take(&start_sem, K_FOREVER);

		memset(script_canvas, 0, sizeof(script_canvas));
		started_at = k_uptime_get();
		for (size_t i = 0; i < ARRAY_SIZE(last_change); i++) {
			last_change[i] = (uint32_t)started_at;
		}

		script_engine->run(script_path);

		if (listening != ACCEL_LISTEN_OFF) {
			listening = ACCEL_LISTEN_OFF;
			accel_listen(listening);
		}
		atomic_set(&running, 0);
		k_sem_give(&idle_sem);
	}
}

void script_wake(void)
{
	k_sem_give(&wake_sem);
}

void script_input(enum script_button button, bool pressed)
{
	struct input_event_msg msg = {.at = k_uptime_get_32(), .button = button, .pressed = pressed};

	if (atomic_get(&running) && k_msgq_put(&input_queue, &msg, K_NO_WAIT) == 0) {
		k_sem_give(&wake_sem);
	}
}

void script_motion(enum accel_event event, uint8_t detail)
{
	struct motion_event_msg msg = {.event = event, .detail = detail};

	if (atomic_get(&running) && k_msgq_put(&motion_queue, &msg, K_NO_WAIT) == 0) {
		k_sem_give(&wake_sem);
	}
}

void script_beat(float bpm)
{
	if (!atomic_get(&running)) {
		return;
	}
	k_spinlock_key_t key = k_spin_lock(&shown_lock);

	beat.waiting = true;
	beat.bpm = bpm;
	beat.at = k_uptime_ticks();
	k_spin_unlock(&shown_lock, key);
	k_sem_give(&wake_sem);
}

uint32_t script_beat_delay(void)
{
	return beat_delay_us;
}

static void forget_hash(void)
{
	k_spinlock_key_t key = k_spin_lock(&shown_lock);
	script_hash_valid = false;
	k_spin_unlock(&shown_lock, key);
}

void script_stop(void)
{
	forget_hash();
	if (!atomic_get(&running)) {
		return;
	}
	atomic_set(&stop_requested, 1);
	k_sem_give(&wake_sem);
	if (k_sem_take(&idle_sem, STOP_TIMEOUT) != 0) {
		LOG_ERR("%s does not stop", script_path);
	}
	/* in case it had only just compiled */
	forget_hash();
}

static int start(const struct script_engine *engine, const char *path, const uint8_t *data,
		 size_t len)
{
	static bool thread_started;

	script_stop();
	if (atomic_get(&running)) {
		return -EBUSY;
	}
	if (strlen(path) >= sizeof(script_path)) {
		return -ENAMETOOLONG;
	}
	if (!thread_started) {
		k_thread_create(&thread, stack, K_THREAD_STACK_SIZEOF(stack),
				thread_main, NULL, NULL, NULL, PRIORITY, 0, K_NO_WAIT);
		k_thread_name_set(&thread, "script");
		thread_started = true;
	}

	script_engine = engine;
	data_len = len;
	if (len) {
		memcpy(&script_heap[HEAP_SIZE - len], data, len);
	}
	k_spinlock_key_t key = k_spin_lock(&shown_lock);
	strcpy(script_path, path);
	shown_fresh = false;
	memset(&beat, 0, sizeof(beat));
	last_error[0] = '\0';
	k_spin_unlock(&shown_lock, key);
	atomic_set(&stop_requested, 0);
	/* discard events for the previous script */
	k_msgq_purge(&input_queue);
	k_msgq_purge(&motion_queue);
	/* tell the new script which side is up */
	enum accel_side side;
	bool moving;

	if (accel_state(&side, &moving)) {
		struct motion_event_msg start[] = {
			{.event = ACCEL_ORIENTATION, .detail = side},
			{.event = moving ? ACCEL_MOVING : ACCEL_STILL},
		};
		for (size_t i = 0; i < ARRAY_SIZE(start); i++) {
			k_msgq_put(&motion_queue, &start[i], K_NO_WAIT);
		}
	}
	k_sem_reset(&wake_sem);
	k_sem_reset(&loaded_sem);
	k_sem_reset(&idle_sem);
	atomic_set(&running, 1);
	k_sem_give(&start_sem);

	if (k_sem_take(&loaded_sem, LOAD_TIMEOUT) != 0) {
		LOG_ERR("%s did not load in time", path);
		script_stop();
		return -ETIMEDOUT;
	}
	return load_result;
}

int script_start(const struct script_engine *engine, const char *path)
{
	return start(engine, path, NULL, 0);
}

#ifdef CONFIG_BADGE_PYTHON
int script_start_data(const char *name, const uint8_t *data, size_t len)
{
	return start(&python_engine, name, data, len);
}
#endif

bool script_status(char *path, size_t path_len, char *error, size_t error_len)
{
	k_spinlock_key_t key = k_spin_lock(&shown_lock);

	strncpy(path, script_path, path_len - 1);
	path[path_len - 1] = '\0';
	strncpy(error, last_error, error_len - 1);
	error[error_len - 1] = '\0';
	k_spin_unlock(&shown_lock, key);
	return atomic_get(&running);
}

/* the beat the frame being displayed shows */
static int64_t displayed_beat;

bool script_frame(struct led_rgb *out, size_t n, k_timeout_t wait)
{
	bool fresh;

	k_sem_take(&beat_sem, wait);
	k_spinlock_key_t key = k_spin_lock(&shown_lock);

	fresh = shown_fresh;
	if (fresh) {
		memcpy(out, shown, MIN(n, (size_t)SCRIPT_LEDS) * sizeof(*out));
		shown_fresh = false;
		displayed_beat = beat.shown;
		beat.shown = 0;
	}
	k_spin_unlock(&shown_lock, key);
	return fresh;
}

void script_frame_shown(void)
{
	if (displayed_beat == 0) {
		return;
	}
	uint32_t took = k_ticks_to_us_floor32(k_uptime_ticks() - displayed_beat);

	displayed_beat = 0;
	if (took < BEAT_DELAY_MAX_US) {
		beat_delay_us += ((int32_t)took - (int32_t)beat_delay_us) / 4;
	}
}
