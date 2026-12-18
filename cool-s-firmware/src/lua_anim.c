/* Runs one Lua script at a time for LED animations, see docs/LUA.md */
#include "lua_anim.h"

#include <errno.h>
#include <math.h>
#include <string.h>
#include <sys/time.h>

#include <zephyr/kernel.h>
#include <zephyr/fs/fs.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/sys_heap.h>
#include <zephyr/random/random.h>

#include <lua.h>
#include <lauxlib.h>
#include <lualib.h>
#include <luaz_utils.h>

#include "accel.h"

LOG_MODULE_REGISTER(lua_anim, LOG_LEVEL_INF);

#define STRIP_NUM_PIXELS DT_PROP(DT_ALIAS(led_strip), chain_length)

#define LUA_HEAP_SIZE (40 * 1024)
/* Lua's C recursion is limited by LUAI_MAXCCALLS (CMakeLists.txt) */
#define LUA_STACK_SIZE (10 * 1024)
#define LUA_PRIORITY K_LOWEST_APPLICATION_THREAD_PRIO
/* VM instructions between checks for a stop request */
#define HOOK_INTERVAL 1000
#define LOAD_TIMEOUT K_SECONDS(3)
#define STOP_TIMEOUT K_SECONDS(1)
#define DEFAULT_FPS 50
#define MAX_FPS 100

/* error raised to stop a script */
#define STOP_MESSAGE "stopped"

/* LED positions from web/js/badge-layout.js, x and y scaled to 0..255 */
static const uint8_t led_position[][2] = {
	{244, 109}, {244, 92}, {244, 76}, {244, 61}, {244, 46}, {221, 30},
	{181, 15}, {119, 0}, {60, 15}, {23, 30}, {0, 45}, {0, 61},
	{0, 76}, {0, 92}, {28, 110}, {96, 125}, {164, 140}, {252, 156},
	{255, 175}, {255, 190}, {255, 207}, {253, 224}, {194, 241}, {126, 255},
	{65, 241}, {11, 224}, {6, 207}, {6, 190}, {6, 172}, {6, 157},
};
BUILD_ASSERT(ARRAY_SIZE(led_position) == STRIP_NUM_PIXELS, "LED positions do not match the strip");

static K_THREAD_STACK_DEFINE(lua_stack, LUA_STACK_SIZE);
static struct k_thread lua_thread;
static uint8_t heap_mem[LUA_HEAP_SIZE] __aligned(8);
static struct sys_heap heap;

/* the picture the script draws on */
static struct led_rgb canvas[STRIP_NUM_PIXELS];
/* the last frame shown */
static struct led_rgb shown[STRIP_NUM_PIXELS];
static bool shown_fresh;
static struct k_spinlock shown_lock;

static char script_path[64];
static char last_error[160];
static int load_result;
static int64_t started_at;
static atomic_t stop_requested;
static atomic_t running;

static K_SEM_DEFINE(start_sem, 0, 1);
static K_SEM_DEFINE(loaded_sem, 0, 1);
static K_SEM_DEFINE(idle_sem, 0, 1);
/* wakes sleep() early */
static K_SEM_DEFINE(wake_sem, 0, 1);

struct input_event_msg {
	uint32_t at; /* uptime in ms when it happened */
	uint8_t button; /* enum lua_button */
	uint8_t pressed;
};
K_MSGQ_DEFINE(input_queue, sizeof(struct input_event_msg), 8, 4);
static const char *const button_names[] = {
	[LUA_BUTTON_LEFT] = "left",
	[LUA_BUTTON_RIGHT] = "right",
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
/* prevents nested input() and motion() calls */
static bool in_input;

static void check_stop(lua_State *L)
{
	if (atomic_get(&stop_requested)) {
		luaL_error(L, STOP_MESSAGE);
	}
}

static void stop_hook(lua_State *L, lua_Debug *ar)
{
	ARG_UNUSED(ar);
	check_stop(L);
}

static void publish(void)
{
	k_spinlock_key_t key = k_spin_lock(&shown_lock);
	memcpy(shown, canvas, sizeof(shown));
	shown_fresh = true;
	k_spin_unlock(&shown_lock, key);
}

/* pcall() that lets stop requests through */
static int l_pcall(lua_State *L)
{
	luaL_checkany(L, 1);
	int status = lua_pcall(L, lua_gettop(L) - 1, LUA_MULTRET, 0);

	check_stop(L);
	lua_pushboolean(L, status == LUA_OK);
	lua_insert(L, 1);
	return lua_gettop(L);
}

/* ---- colours: packed 0xRRGGBB integers ---- */

static uint8_t clamp_channel(lua_Number v)
{
	return v <= 0 ? 0 : v >= 255 ? 255 : (uint8_t)(v + 0.5f);
}

static lua_Integer pack(uint8_t r, uint8_t g, uint8_t b)
{
	return ((lua_Integer)r << 16) | ((lua_Integer)g << 8) | b;
}

static struct led_rgb unpack(lua_Integer c)
{
	return (struct led_rgb){.r = (c >> 16) & 0xff, .g = (c >> 8) & 0xff, .b = c & 0xff};
}

/* a colour from arguments at idx: either one packed integer or r, g, b */
static struct led_rgb color_arg(lua_State *L, int idx)
{
	if (lua_gettop(L) >= idx + 2) {
		return (struct led_rgb){
			.r = clamp_channel(luaL_checknumber(L, idx)),
			.g = clamp_channel(luaL_checknumber(L, idx + 1)),
			.b = clamp_channel(luaL_checknumber(L, idx + 2)),
		};
	}
	return unpack(luaL_optinteger(L, idx, 0));
}

static lua_Number fract(lua_Number x)
{
	return x - floorf(x);
}

/* rgb(r, g, b): channels 0..255, clamped */
static int l_rgb(lua_State *L)
{
	struct led_rgb c = color_arg(L, 1);
	lua_pushinteger(L, pack(c.r, c.g, c.b));
	return 1;
}

/* hsv(h, s, v): h wraps around at 1, s and v are 0..1 and default to 1 */
static int l_hsv(lua_State *L)
{
	lua_Number h = fract(luaL_checknumber(L, 1)) * 6;
	lua_Number s = luaL_optnumber(L, 2, 1);
	lua_Number v = luaL_optnumber(L, 3, 1) * 255;
	int sector = (int)h;
	lua_Number f = h - sector;
	lua_Number p = v * (1 - s);
	lua_Number q = v * (1 - s * f);
	lua_Number t = v * (1 - s * (1 - f));
	lua_Number r, g, b;

	switch (sector) {
	case 0: r = v; g = t; b = p; break;
	case 1: r = q; g = v; b = p; break;
	case 2: r = p; g = v; b = t; break;
	case 3: r = p; g = q; b = v; break;
	case 4: r = t; g = p; b = v; break;
	default: r = v; g = p; b = q; break;
	}
	lua_pushinteger(L, pack(clamp_channel(r), clamp_channel(g), clamp_channel(b)));
	return 1;
}

/* mix(a, b, t): from colour a at t = 0 to b at t = 1 */
static int l_mix(lua_State *L)
{
	struct led_rgb a = unpack(luaL_checkinteger(L, 1));
	struct led_rgb b = unpack(luaL_checkinteger(L, 2));
	lua_Number t = luaL_checknumber(L, 3);

	t = t < 0 ? 0 : t > 1 ? 1 : t;
	lua_pushinteger(L, pack(clamp_channel(a.r + (b.r - a.r) * t),
				clamp_channel(a.g + (b.g - a.g) * t),
				clamp_channel(a.b + (b.b - a.b) * t)));
	return 1;
}

/* dim(c, f): c with every channel times f */
static int l_dim(lua_State *L)
{
	struct led_rgb c = unpack(luaL_checkinteger(L, 1));
	lua_Number f = luaL_checknumber(L, 2);

	lua_pushinteger(L, pack(clamp_channel(c.r * f), clamp_channel(c.g * f),
				clamp_channel(c.b * f)));
	return 1;
}

/* split(c): r, g, b */
static int l_split(lua_State *L)
{
	struct led_rgb c = unpack(luaL_checkinteger(L, 1));

	lua_pushinteger(L, c.r);
	lua_pushinteger(L, c.g);
	lua_pushinteger(L, c.b);
	return 3;
}

/* ---- buttons ---- */

/*
 * Calls the script's input(button, pressed, seconds) for each waiting change.
 * seconds is the time since the button's previous change.
 */
static void dispatch_input(lua_State *L)
{
	struct input_event_msg msg;

	if (in_input) {
		return;
	}
	while (k_msgq_get(&input_queue, &msg, K_NO_WAIT) == 0) {
		/* handles the uptime wrapping around */
		int32_t ms = MAX((int32_t)(msg.at - last_change[msg.button]), 0);

		last_change[msg.button] = msg.at;
		if (lua_getglobal(L, "input") != LUA_TFUNCTION) {
			lua_pop(L, 1);
			continue;
		}
		lua_pushstring(L, button_names[msg.button]);
		lua_pushboolean(L, msg.pressed);
		lua_pushnumber(L, (lua_Number)ms / 1000);
		in_input = true;
		lua_call(L, 3, 0);
		in_input = false;
		check_stop(L);
	}

	struct motion_event_msg motion;

	while (k_msgq_get(&motion_queue, &motion, K_NO_WAIT) == 0) {
		if (lua_getglobal(L, "motion") != LUA_TFUNCTION) {
			lua_pop(L, 1);
			continue;
		}
		lua_pushstring(L, event_names[motion.event]);
		int args = 1;

		if (motion.event == ACCEL_TAP || motion.event == ACCEL_DOUBLE_TAP) {
			lua_pushstring(L, axis_names[motion.detail]);
			args++;
		} else if (motion.event == ACCEL_ORIENTATION) {
			lua_pushstring(L, side_names[motion.detail]);
			args++;
		}
		in_input = true;
		lua_call(L, args, 0);
		in_input = false;
		check_stop(L);
	}
}

/* sleeps until the deadline while handling events */
static void wait_until(lua_State *L, int64_t deadline)
{
	for (;;) {
		dispatch_input(L);
		int64_t wait = deadline - k_uptime_get();
		if (wait <= 0) {
			return;
		}
		k_sem_take(&wake_sem, K_MSEC(wait));
		check_stop(L);
	}
}

void lua_anim_input(enum lua_button button, bool pressed)
{
	struct input_event_msg msg = {.at = k_uptime_get_32(), .button = button, .pressed = pressed};

	if (atomic_get(&running) && k_msgq_put(&input_queue, &msg, K_NO_WAIT) == 0) {
		k_sem_give(&wake_sem);
	}
}

void lua_anim_motion(enum accel_event event, uint8_t detail)
{
	struct motion_event_msg msg = {.event = event, .detail = detail};

	if (atomic_get(&running) && k_msgq_put(&motion_queue, &msg, K_NO_WAIT) == 0) {
		k_sem_give(&wake_sem);
	}
}

/* ---- timing and shapes ---- */

/* sleep(ms) */
static int l_sleep(lua_State *L)
{
	lua_Integer ms = luaL_checkinteger(L, 1);

	wait_until(L, k_uptime_get() + MAX(ms, 0));
	check_stop(L);
	return 0;
}

/* millis(): milliseconds since the script started */
static int l_millis(lua_State *L)
{
	lua_pushinteger(L, (lua_Integer)(k_uptime_get() - started_at));
	return 1;
}

/* accel(): x, y, z in g, nil without an accelerometer */
static int l_accel(lua_State *L)
{
	float g[3];

	if (accel_read(g) < 0) {
		lua_pushnil(L);
		return 1;
	}
	for (int i = 0; i < 3; i++) {
		lua_pushnumber(L, (lua_Number)g[i]);
	}
	return 3;
}

/*
 * sound(): vibration above 30 Hz in mg RMS since the last call, nil without an
 * accelerometer. The first call starts listening.
 */
static bool listening;

static int l_sound(lua_State *L)
{
	float mg;

	if (!listening) {
		listening = true;
		accel_listen(true);
	}
	if (accel_sound(&mg) < 0) {
		lua_pushnil(L);
		return 1;
	}
	lua_pushnumber(L, (lua_Number)mg);
	return 1;
}

/* now(): seconds since the script started */
static int l_now(lua_State *L)
{
	lua_pushnumber(L, (lua_Number)(k_uptime_get() - started_at) / 1000);
	return 1;
}

/* wave(x): a sine from 0 to 1 and back, once per 1 of x, starting at 0 */
static int l_wave(lua_State *L)
{
	lua_Number x = luaL_checknumber(L, 1);

	lua_pushnumber(L, 0.5f - 0.5f * cosf(fract(x) * 6.2831853f));
	return 1;
}

/* tri(x): like wave() but in straight lines */
static int l_tri(lua_State *L)
{
	lua_Number x = fract(luaL_checknumber(L, 1));

	lua_pushnumber(L, x < 0.5f ? 2 * x : 2 - 2 * x);
	return 1;
}

/* clamp(x, lo, hi), lo and hi default to 0 and 1 */
static int l_clamp(lua_State *L)
{
	lua_Number x = luaL_checknumber(L, 1);
	lua_Number lo = luaL_optnumber(L, 2, 0);
	lua_Number hi = luaL_optnumber(L, 3, 1);

	lua_pushnumber(L, x < lo ? lo : x > hi ? hi : x);
	return 1;
}

/* lerp(a, b, t) */
static int l_lerp(lua_State *L)
{
	lua_Number a = luaL_checknumber(L, 1);
	lua_Number b = luaL_checknumber(L, 2);

	lua_pushnumber(L, a + (b - a) * luaL_checknumber(L, 3));
	return 1;
}

/* ---- the led table ---- */

/* LED numbers start at 1 and wrap around */
static int led_index(lua_State *L, int idx)
{
	lua_Integer i = (lua_Integer)floorf(luaL_checknumber(L, idx)) - 1;

	i %= STRIP_NUM_PIXELS;
	return i < 0 ? i + STRIP_NUM_PIXELS : i;
}

/* led.set(i, c) or led.set(i, r, g, b) */
static int l_led_set(lua_State *L)
{
	int i = led_index(L, 1);

	canvas[i] = color_arg(L, 2);
	return 0;
}

/* led.add(i, c): adds to the LED's colour */
static int l_led_add(lua_State *L)
{
	int i = led_index(L, 1);
	struct led_rgb c = color_arg(L, 2);

	canvas[i].r = MIN(canvas[i].r + c.r, 255);
	canvas[i].g = MIN(canvas[i].g + c.g, 255);
	canvas[i].b = MIN(canvas[i].b + c.b, 255);
	return 0;
}

/* led.get(i): the colour as a packed integer */
static int l_led_get(lua_State *L)
{
	struct led_rgb c = canvas[led_index(L, 1)];

	lua_pushinteger(L, pack(c.r, c.g, c.b));
	return 1;
}

/* led.fill(c) or led.fill(r, g, b) */
static int l_led_fill(lua_State *L)
{
	struct led_rgb c = color_arg(L, 1);

	for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
		canvas[i] = c;
	}
	return 0;
}

static int l_led_clear(lua_State *L)
{
	ARG_UNUSED(L);
	memset(canvas, 0, sizeof(canvas));
	return 0;
}

/* led.fade(f): multiplies every LED by f */
static int l_led_fade(lua_State *L)
{
	lua_Number f = luaL_checknumber(L, 1);

	for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
		canvas[i].r = clamp_channel(canvas[i].r * f);
		canvas[i].g = clamp_channel(canvas[i].g * f);
		canvas[i].b = clamp_channel(canvas[i].b * f);
	}
	return 0;
}

/* led.rotate(n): moves every colour n LEDs further along the chain */
static int l_led_rotate(lua_State *L)
{
	struct led_rgb copy[STRIP_NUM_PIXELS];
	lua_Integer n = luaL_optinteger(L, 1, 1) % STRIP_NUM_PIXELS;

	if (n < 0) {
		n += STRIP_NUM_PIXELS;
	}
	memcpy(copy, canvas, sizeof(copy));
	for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
		canvas[(i + n) % STRIP_NUM_PIXELS] = copy[i];
	}
	return 0;
}

/* led.show(): displays the current picture */
static int l_led_show(lua_State *L)
{
	check_stop(L);
	publish();
	return 0;
}

static const luaL_Reg led_funcs[] = {
	{"set", l_led_set},
	{"add", l_led_add},
	{"get", l_led_get},
	{"fill", l_led_fill},
	{"clear", l_led_clear},
	{"fade", l_led_fade},
	{"rotate", l_led_rotate},
	{"show", l_led_show},
	{NULL, NULL},
};

static const luaL_Reg global_funcs[] = {
	{"pcall", l_pcall},
	{"rgb", l_rgb},
	{"hsv", l_hsv},
	{"mix", l_mix},
	{"dim", l_dim},
	{"split", l_split},
	{"sleep", l_sleep},
	{"millis", l_millis},
	{"now", l_now},
	{"wave", l_wave},
	{"tri", l_tri},
	{"clamp", l_clamp},
	{"lerp", l_lerp},
	{"accel", l_accel},
	{"sound", l_sound},
	{NULL, NULL},
};

static const struct {
	const char *name;
	uint32_t value;
} named_colors[] = {
	{"BLACK", 0x000000}, {"WHITE", 0xffffff}, {"RED", 0xff0000},
	{"GREEN", 0x00ff00}, {"BLUE", 0x0000ff}, {"YELLOW", 0xffff00},
	{"CYAN", 0x00ffff}, {"MAGENTA", 0xff00ff}, {"ORANGE", 0xff6000},
	{"PURPLE", 0x8000ff}, {"PINK", 0xff2080},
};

/* led.x and led.y: positions from 0 to 1, by LED number */
static void push_positions(lua_State *L, int axis)
{
	lua_createtable(L, STRIP_NUM_PIXELS, 0);
	for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
		lua_pushnumber(L, led_position[i][axis] / 255.0f);
		lua_rawseti(L, -2, i + 1);
	}
}

static void open_api(lua_State *L)
{
	luaz_openlibs(L);
	luaL_requiref(L, LUA_MATHLIBNAME, luaopen_math, 1);
	/* Lua's default seed is only the uptime here */
	lua_getfield(L, -1, "randomseed");
	lua_pushinteger(L, (lua_Integer)sys_rand32_get());
	lua_call(L, 1, 0);
	luaL_requiref(L, LUA_TABLIBNAME, luaopen_table, 1);
	lua_pop(L, 2);

	lua_pushglobaltable(L);
	/* Removed as they could catch or ignore stop requests, load bytecode or use stdio */
	static const char *const removed[] = {"require", "load", "loadfile", "dofile", "xpcall"};
	for (size_t i = 0; i < ARRAY_SIZE(removed); i++) {
		lua_pushnil(L);
		lua_setfield(L, -2, removed[i]);
	}
	luaL_setfuncs(L, global_funcs, 0);
	for (size_t i = 0; i < ARRAY_SIZE(named_colors); i++) {
		lua_pushinteger(L, named_colors[i].value);
		lua_setfield(L, -2, named_colors[i].name);
	}
	lua_pop(L, 1);

	luaL_newlib(L, led_funcs);
	lua_pushinteger(L, STRIP_NUM_PIXELS);
	lua_setfield(L, -2, "count");
	push_positions(L, 0);
	lua_setfield(L, -2, "x");
	push_positions(L, 1);
	lua_setfield(L, -2, "y");
	lua_setglobal(L, "led");
}

/* opens the libraries and leaves the compiled script on the stack */
static int load_script(lua_State *L)
{
	struct fs_dirent info;
	struct fs_file_t file;
	char name[sizeof(script_path) + 1];
	const char *base = strrchr(script_path, '/');
	int rc;

	open_api(L);

	rc = fs_stat(script_path, &info);
	if (rc < 0) {
		return luaL_error(L, "%s: cannot open (%d)", script_path, rc);
	}
	if (info.type != FS_DIR_ENTRY_FILE || info.size == 0 ||
	    info.size > LUA_SCRIPT_MAX_SIZE) {
		return luaL_error(L, "%s: empty or larger than %d bytes", script_path,
				  LUA_SCRIPT_MAX_SIZE);
	}
	/* as userdata, so it gets garbage collected */
	char *text = lua_newuserdatauv(L, info.size, 0);
	fs_file_t_init(&file);
	rc = fs_open(&file, script_path, FS_O_READ);
	if (rc < 0) {
		return luaL_error(L, "%s: cannot open (%d)", script_path, rc);
	}
	ssize_t got = fs_read(&file, text, info.size);
	fs_close(&file);
	if (got != (ssize_t)info.size) {
		return luaL_error(L, "%s: read error (%d)", script_path, (int)got);
	}

	/* for error messages like "name.lua:12: ..." */
	snprintf(name, sizeof(name), "@%s", base ? base + 1 : script_path);
	/* text only, malformed bytecode can crash the VM */
	if (luaL_loadbufferx(L, text, info.size, name, "t") != LUA_OK) {
		return lua_error(L);
	}
	return 1;
}

/* Runs the script, then calls its frame(t, dt) at the global fps if it has one */
static int run_script(lua_State *L)
{
	lua_call(L, 0, 0);
	if (lua_getglobal(L, "frame") != LUA_TFUNCTION) {
		return 0;
	}
	lua_pop(L, 1);

	int64_t last = k_uptime_get();
	for (;;) {
		lua_Integer fps = (lua_getglobal(L, "fps"), luaL_optinteger(L, -1, DEFAULT_FPS));
		lua_pop(L, 1);
		fps = CLAMP(fps, 1, MAX_FPS);

		int64_t now = k_uptime_get();
		lua_getglobal(L, "frame");
		lua_pushnumber(L, (lua_Number)(now - started_at) / 1000);
		lua_pushnumber(L, (lua_Number)(now - last) / 1000);
		lua_call(L, 2, 0);
		check_stop(L);
		publish();

		last = now;
		/* always yield a little */
		wait_until(L, MAX(now + 1000 / fps, k_uptime_get() + 1));
	}
}

/* every other LED red */
static void show_error(void)
{
	for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
		canvas[i] = (struct led_rgb){.r = (i % 2) ? 0 : 255};
	}
	publish();
}

static void report(lua_State *L, const char *what)
{
	const char *msg = lua_tostring(L, -1);

	if (atomic_get(&stop_requested)) {
		return;
	}
	if (!msg) {
		msg = "(error object is not a string)";
	}
	LOG_ERR("Lua %s: %s", what, msg);
	k_spinlock_key_t key = k_spin_lock(&shown_lock);
	strncpy(last_error, msg, sizeof(last_error) - 1);
	last_error[sizeof(last_error) - 1] = '\0';
	k_spin_unlock(&shown_lock, key);
	show_error();
}

static void lua_thread_main(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	for (;;) {
		k_sem_take(&start_sem, K_FOREVER);

		sys_heap_init(&heap, heap_mem, sizeof(heap_mem));
		memset(canvas, 0, sizeof(canvas));
		/* may still be set after an error in input() */
		in_input = false;
		started_at = k_uptime_get();
		for (size_t i = 0; i < ARRAY_SIZE(last_change); i++) {
			last_change[i] = (uint32_t)started_at;
		}

		lua_State *L = lua_newstate(lua_zephyr_allocator, &heap, sys_rand32_get());
		if (!L) {
			LOG_ERR("Lua: no memory for a state");
			load_result = -ENOMEM;
			k_sem_give(&loaded_sem);
		} else {
			lua_pushcfunction(L, load_script);
			int rc = lua_pcall(L, 0, 1, 0);
			load_result = rc == LUA_OK ? 0 : rc == LUA_ERRMEM ? -ENOMEM : -EINVAL;
			if (rc != LUA_OK) {
				report(L, "load error");
			}
			k_sem_give(&loaded_sem);

			if (rc == LUA_OK) {
				LOG_INF("Running %s", script_path);
				lua_sethook(L, stop_hook, LUA_MASKCOUNT, HOOK_INTERVAL);
				lua_pushcfunction(L, run_script);
				lua_insert(L, -2);
				if (lua_pcall(L, 1, 0, 0) != LUA_OK) {
					report(L, "error");
				} else {
					LOG_INF("%s finished", script_path);
				}
				/* finalizers must not be interrupted */
				lua_sethook(L, NULL, 0, 0);
			}
			lua_close(L);
		}
		if (listening) {
			listening = false;
			accel_listen(false);
		}

		atomic_set(&running, 0);
		k_sem_give(&idle_sem);
	}
}

/* Needed by Lua's time(). The badge has no clock, so this is the uptime. */
int gettimeofday(struct timeval *tv, void *tz)
{
	ARG_UNUSED(tz);
	int64_t us = k_ticks_to_us_floor64(k_uptime_ticks());

	tv->tv_sec = us / USEC_PER_SEC;
	tv->tv_usec = us % USEC_PER_SEC;
	return 0;
}

void lua_anim_stop(void)
{
	if (!atomic_get(&running)) {
		return;
	}
	atomic_set(&stop_requested, 1);
	k_sem_give(&wake_sem);
	if (k_sem_take(&idle_sem, STOP_TIMEOUT) != 0) {
		LOG_ERR("Lua script does not stop");
	}
}

int lua_anim_start(const char *path)
{
	static bool thread_started;

	lua_anim_stop();
	if (atomic_get(&running)) {
		return -EBUSY;
	}
	if (strlen(path) >= sizeof(script_path)) {
		return -ENAMETOOLONG;
	}
	if (!thread_started) {
		k_thread_create(&lua_thread, lua_stack, K_THREAD_STACK_SIZEOF(lua_stack),
				lua_thread_main, NULL, NULL, NULL, LUA_PRIORITY, 0, K_NO_WAIT);
		k_thread_name_set(&lua_thread, "lua");
		thread_started = true;
	}

	strcpy(script_path, path);
	k_spinlock_key_t key = k_spin_lock(&shown_lock);
	shown_fresh = false;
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
		LOG_ERR("Lua script did not load in time");
		lua_anim_stop();
		return -ETIMEDOUT;
	}
	return load_result;
}

bool lua_anim_status(char *path, size_t path_len, char *error, size_t error_len)
{
	k_spinlock_key_t key = k_spin_lock(&shown_lock);

	strncpy(path, script_path, path_len - 1);
	path[path_len - 1] = '\0';
	strncpy(error, last_error, error_len - 1);
	error[error_len - 1] = '\0';
	k_spin_unlock(&shown_lock, key);
	return atomic_get(&running);
}

bool lua_anim_frame(struct led_rgb *out, size_t n)
{
	bool fresh;
	k_spinlock_key_t key = k_spin_lock(&shown_lock);

	fresh = shown_fresh;
	if (fresh) {
		memcpy(out, shown, MIN(n, (size_t)STRIP_NUM_PIXELS) * sizeof(*out));
		shown_fresh = false;
	}
	k_spin_unlock(&shown_lock, key);
	return fresh;
}
