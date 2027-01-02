/* Lua scripts, see docs/LUA.md */
#include "script.h"

#include <errno.h>
#include <math.h>
#include <string.h>
#include <sys/time.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/sys_heap.h>
#include <zephyr/random/random.h>

#include <lua.h>
#include <lauxlib.h>
#include <lualib.h>
#include <luaz_utils.h>

#include "accel.h"
#include "sim/sim.h"

LOG_MODULE_REGISTER(lua_anim, LOG_LEVEL_INF);

/* limited by the Lua heap */
#define SCRIPT_MAX_SIZE (12 * 1024)
#define LUA_HEAP_SIZE (40 * 1024)
/* VM instructions between checks for a stop request */
#define HOOK_INTERVAL 1000

/* error raised to stop a script */
#define STOP_MESSAGE "stopped"

static struct sys_heap heap;

/* prevents nested input() and motion() calls */
static bool in_input;

static void check_stop(lua_State *L)
{
	if (script_stopping()) {
		luaL_error(L, STOP_MESSAGE);
	}
}

static void stop_hook(lua_State *L, lua_Debug *ar)
{
	ARG_UNUSED(ar);
	if (IS_ENABLED(CONFIG_BADGE_SIMULATOR)) {
		sim_script_ran(HOOK_INTERVAL);
	}
	check_stop(L);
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

static void push_color(lua_State *L, struct led_rgb c)
{
	lua_pushinteger(L, (lua_Integer)script_pack(c));
}

/* a colour from arguments at idx: either one packed integer or r, g, b */
static struct led_rgb color_arg(lua_State *L, int idx)
{
	if (lua_gettop(L) >= idx + 2) {
		return (struct led_rgb){
			.r = script_channel(luaL_checknumber(L, idx)),
			.g = script_channel(luaL_checknumber(L, idx + 1)),
			.b = script_channel(luaL_checknumber(L, idx + 2)),
		};
	}
	return script_unpack(luaL_optinteger(L, idx, 0));
}

/* rgb(r, g, b): channels 0..255, clamped */
static int l_rgb(lua_State *L)
{
	push_color(L, color_arg(L, 1));
	return 1;
}

/* hsv(h, s, v): h wraps around at 1, s and v are 0..1 and default to 1 */
static int l_hsv(lua_State *L)
{
	lua_Number h = luaL_checknumber(L, 1);
	lua_Number s = luaL_optnumber(L, 2, 1);
	lua_Number v = luaL_optnumber(L, 3, 1);

	push_color(L, script_hsv(h, s, v));
	return 1;
}

/* mix(a, b, t): from colour a at t = 0 to b at t = 1 */
static int l_mix(lua_State *L)
{
	struct led_rgb a = script_unpack(luaL_checkinteger(L, 1));
	struct led_rgb b = script_unpack(luaL_checkinteger(L, 2));

	push_color(L, script_mix(a, b, luaL_checknumber(L, 3)));
	return 1;
}

/* dim(c, f): c with every channel times f */
static int l_dim(lua_State *L)
{
	struct led_rgb c = script_unpack(luaL_checkinteger(L, 1));

	push_color(L, script_dim(c, luaL_checknumber(L, 2)));
	return 1;
}

/* split(c): r, g, b */
static int l_split(lua_State *L)
{
	struct led_rgb c = script_unpack(luaL_checkinteger(L, 1));

	lua_pushinteger(L, c.r);
	lua_pushinteger(L, c.g);
	lua_pushinteger(L, c.b);
	return 3;
}

/* ---- events ---- */

/* Calls the script's input() or motion() for each waiting event */
static void dispatch_events(lua_State *L)
{
	struct script_event event;

	if (in_input) {
		return;
	}
	while (script_next_event(&event)) {
		int args = 1;

		if (lua_getglobal(L, event.motion ? "motion" : "input") != LUA_TFUNCTION) {
			lua_pop(L, 1);
			continue;
		}
		lua_pushstring(L, event.name);
		if (!event.motion) {
			lua_pushboolean(L, event.pressed);
			lua_pushnumber(L, (lua_Number)event.seconds);
			args = 3;
		} else if (event.detail) {
			lua_pushstring(L, event.detail);
			args = 2;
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
	do {
		check_stop(L);
		dispatch_events(L);
	} while (script_wait(deadline));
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
	lua_pushinteger(L, (lua_Integer)script_millis());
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
static int l_sound(lua_State *L)
{
	float mg;

	if (script_sound(&mg) < 0) {
		lua_pushnil(L);
		return 1;
	}
	lua_pushnumber(L, (lua_Number)mg);
	return 1;
}

/* now(): seconds since the script started */
static int l_now(lua_State *L)
{
	lua_pushnumber(L, (lua_Number)script_millis() / 1000);
	return 1;
}

/* wave(x): a sine from 0 to 1 and back, once per 1 of x, starting at 0 */
static int l_wave(lua_State *L)
{
	lua_pushnumber(L, script_wave(luaL_checknumber(L, 1)));
	return 1;
}

/* tri(x): like wave() but in straight lines */
static int l_tri(lua_State *L)
{
	lua_pushnumber(L, script_tri(luaL_checknumber(L, 1)));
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

	i %= SCRIPT_LEDS;
	return i < 0 ? i + SCRIPT_LEDS : i;
}

/* led.set(i, c) or led.set(i, r, g, b) */
static int l_led_set(lua_State *L)
{
	int i = led_index(L, 1);

	script_canvas[i] = color_arg(L, 2);
	return 0;
}

/* led.add(i, c): adds to the LED's colour */
static int l_led_add(lua_State *L)
{
	int i = led_index(L, 1);

	script_add(i, color_arg(L, 2));
	return 0;
}

/* led.get(i): the colour as a packed integer */
static int l_led_get(lua_State *L)
{
	push_color(L, script_canvas[led_index(L, 1)]);
	return 1;
}

/* led.fill(c) or led.fill(r, g, b) */
static int l_led_fill(lua_State *L)
{
	script_fill(color_arg(L, 1));
	return 0;
}

static int l_led_clear(lua_State *L)
{
	ARG_UNUSED(L);
	memset(script_canvas, 0, sizeof(script_canvas));
	return 0;
}

/* led.fade(f): multiplies every LED by f */
static int l_led_fade(lua_State *L)
{
	script_fade(luaL_checknumber(L, 1));
	return 0;
}

/* led.rotate(n): moves every colour n LEDs further along the chain */
static int l_led_rotate(lua_State *L)
{
	script_rotate((int)luaL_optinteger(L, 1, 1));
	return 0;
}

/* led.show(): displays the current picture */
static int l_led_show(lua_State *L)
{
	check_stop(L);
	script_show();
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

/* led.x and led.y: positions from 0 to 1, by LED number */
static void push_positions(lua_State *L, int axis)
{
	lua_createtable(L, SCRIPT_LEDS, 0);
	for (int i = 0; i < SCRIPT_LEDS; i++) {
		lua_pushnumber(L, script_led_position[i][axis] / 255.0f);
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
	for (size_t i = 0; i < ARRAY_SIZE(script_colors); i++) {
		lua_pushinteger(L, script_colors[i].value);
		lua_setfield(L, -2, script_colors[i].name);
	}
	lua_pop(L, 1);

	luaL_newlib(L, led_funcs);
	lua_pushinteger(L, SCRIPT_LEDS);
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
	const char *path = lua_touserdata(L, 1);
	const char *base = strrchr(path, '/');
	char name[72];
	size_t size;

	open_api(L);

	int rc = script_read(path, NULL, SCRIPT_MAX_SIZE, &size);
	if (rc == -EFBIG) {
		return luaL_error(L, "%s: empty or larger than %d bytes", path, SCRIPT_MAX_SIZE);
	}
	if (rc < 0) {
		return luaL_error(L, "%s: cannot open (%d)", path, rc);
	}
	/* as userdata, so it gets garbage collected */
	char *text = lua_newuserdatauv(L, size, 0);
	rc = script_read(path, text, size, &size);
	if (rc < 0) {
		return luaL_error(L, "%s: read error (%d)", path, rc);
	}

	/* for error messages like "name.lua:12: ..." */
	snprintf(name, sizeof(name), "@%s", base ? base + 1 : path);
	/* text only, malformed bytecode can crash the VM */
	if (luaL_loadbufferx(L, text, size, name, "t") != LUA_OK) {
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
		lua_Integer fps = (lua_getglobal(L, "fps"), luaL_optinteger(L, -1, SCRIPT_DEFAULT_FPS));
		lua_pop(L, 1);
		fps = CLAMP(fps, 1, SCRIPT_MAX_FPS);

		int64_t now = k_uptime_get();
		lua_getglobal(L, "frame");
		lua_pushnumber(L, (lua_Number)script_millis() / 1000);
		lua_pushnumber(L, (lua_Number)(now - last) / 1000);
		lua_call(L, 2, 0);
		check_stop(L);
		script_show();

		last = now;
		/* always yield a little */
		wait_until(L, MAX(now + 1000 / fps, k_uptime_get() + 1));
	}
}

static void report(lua_State *L, const char *what)
{
	const char *msg = lua_tostring(L, -1);

	if (!script_stopping()) {
		script_failed(what, msg ? msg : "(error object is not a string)");
	}
}

static void run(const char *path)
{
	sys_heap_init(&heap, script_heap, LUA_HEAP_SIZE);
	/* may still be set after an error in input() */
	in_input = false;

	lua_State *L = lua_newstate(lua_zephyr_allocator, &heap, sys_rand32_get());
	if (!L) {
		script_failed("load error", "no memory for a state");
		script_loaded(-ENOMEM);
		return;
	}
	lua_pushcfunction(L, load_script);
	lua_pushlightuserdata(L, (void *)path);
	int rc = lua_pcall(L, 1, 1, 0);
	if (rc != LUA_OK) {
		report(L, "load error");
	}
	script_loaded(rc == LUA_OK ? 0 : rc == LUA_ERRMEM ? -ENOMEM : -EINVAL);

	if (rc == LUA_OK) {
		lua_sethook(L, stop_hook, LUA_MASKCOUNT, HOOK_INTERVAL);
		lua_pushcfunction(L, run_script);
		lua_insert(L, -2);
		if (lua_pcall(L, 1, 0, 0) != LUA_OK) {
			report(L, "error");
		} else {
			LOG_INF("%s finished", path);
		}
		/* finalizers must not be interrupted */
		lua_sethook(L, NULL, 0, 0);
	}
	lua_close(L);
}

const struct script_engine lua_engine = {.name = "Lua", .run = run};

/* Needed by Lua's time(). The badge has no clock, so this is the uptime. */
int gettimeofday(struct timeval *tv, void *tz)
{
	ARG_UNUSED(tz);
	int64_t us = k_ticks_to_us_floor64(k_uptime_ticks());

	tv->tv_sec = us / USEC_PER_SEC;
	tv->tv_usec = us % USEC_PER_SEC;
	return 0;
}
