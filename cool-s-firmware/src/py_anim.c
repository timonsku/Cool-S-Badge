/* Python scripts, see docs/PYTHON.md */
#include "script.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/fs/fs.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/random/random.h>

#include <py/bc.h>
#include <py/compile.h>
#include <py/cstack.h>
#include <py/gc.h>
#include <py/mphal.h>
#include <py/objfun.h>
#include <py/objtuple.h>
#include <py/reader.h>
#include <py/runtime.h>
#include <shared/runtime/gchelper.h>

LOG_MODULE_REGISTER(py_anim, LOG_LEVEL_INF);

/* has to match web/js/formats.js */
#if CONFIG_BADGE_SCRIPT_HEAP_SIZE >= 128 * 1024
#define SCRIPT_MAX_SIZE (96 * 1024)
#else
#define SCRIPT_MAX_SIZE (16 * 1024)
#endif

/* prevents nested input() and motion() calls */
static bool in_input;

/* ---- for MicroPython ---- */

void gc_collect(void)
{
	gc_collect_start();
	gc_helper_collect_regs_and_stack();
	gc_collect_end();
}

void nlr_jump_fail(void *val)
{
	ARG_UNUSED(val);
	LOG_ERR("Uncaught Python exception");
	k_panic();
	CODE_UNREACHABLE;
}

uint32_t py_random_seed(void)
{
	return sys_rand32_get();
}

void mp_hal_stdout_tx_strn_cooked(const char *str, size_t len)
{
	fwrite(str, 1, len, stdout);
}

mp_uint_t mp_hal_ticks_ms(void)
{
	return k_uptime_get_32();
}

mp_uint_t mp_hal_ticks_us(void)
{
	return (mp_uint_t)k_ticks_to_us_floor64(k_uptime_ticks());
}

mp_uint_t mp_hal_ticks_cpu(void)
{
	return k_cycle_get_32();
}

/* ---- arguments ---- */

static struct led_rgb channels(const mp_obj_t *rgb)
{
	return (struct led_rgb){
		.r = script_channel(mp_obj_get_float(rgb[0])),
		.g = script_channel(mp_obj_get_float(rgb[1])),
		.b = script_channel(mp_obj_get_float(rgb[2])),
	};
}

/* a colour, either a packed integer or (r, g, b) */
static struct led_rgb get_color(mp_obj_t obj)
{
	if (mp_obj_is_type(obj, &mp_type_tuple) || mp_obj_is_type(obj, &mp_type_list)) {
		mp_obj_t *rgb;

		mp_obj_get_array_fixed_n(obj, 3, &rgb);
		return channels(rgb);
	}
	return script_unpack(mp_obj_get_int_truncated(obj));
}

/* a colour from one argument or from three */
static struct led_rgb color_args(size_t n, const mp_obj_t *args)
{
	if (n == 2) {
		mp_raise_TypeError(MP_ERROR_TEXT("expected a colour or r, g, b"));
	}
	return n == 3 ? channels(args) : get_color(args[0]);
}

static mp_obj_t new_color(struct led_rgb c)
{
	return MP_OBJ_NEW_SMALL_INT(script_pack(c));
}

/* LED numbers start at 0 and wrap around, fractions round down */
static int get_led(mp_obj_t obj)
{
	mp_int_t i = mp_obj_is_small_int(obj) ? MP_OBJ_SMALL_INT_VALUE(obj)
					      : (mp_int_t)floorf(mp_obj_get_float(obj));

	i %= SCRIPT_LEDS;
	return i < 0 ? i + SCRIPT_LEDS : i;
}

static float arg_or(size_t n_args, const mp_obj_t *args, size_t i, float fallback)
{
	return i < n_args ? mp_obj_get_float(args[i]) : fallback;
}

/* ---- events ---- */

/* How many of at most max positional arguments a function takes */
static size_t accepted_args(mp_obj_t fun, size_t max)
{
	if (!mp_obj_is_type(fun, &mp_type_fun_bc)) {
		return max;
	}
	const byte *ip = ((mp_obj_fun_bc_t *)MP_OBJ_TO_PTR(fun))->bytecode;

	MP_BC_PRELUDE_SIG_DECODE(ip);
	return (scope_flags & MP_SCOPE_FLAG_VARARGS) ? max : MIN(n_pos_args, max);
}

/* A global of the script, MP_OBJ_NULL if there is none */
static mp_obj_t get_global(qstr name)
{
	mp_map_elem_t *elem = mp_map_lookup(&MP_STATE_VM(dict_main).map, MP_OBJ_NEW_QSTR(name),
					    MP_MAP_LOOKUP);

	return elem ? elem->value : MP_OBJ_NULL;
}

/* Leaves out the last arguments if the function does not take them */
static void call(mp_obj_t fun, size_t n_args, const mp_obj_t *args)
{
	mp_call_function_n_kw(fun, accepted_args(fun, n_args), 0, args);
}

static void check_stop(void)
{
	if (script_stopping()) {
		mp_sched_keyboard_interrupt();
	}
	mp_handle_pending(MP_HANDLE_PENDING_CALLBACKS_AND_EXCEPTIONS);
}

static mp_obj_t str_or_none(const char *str)
{
	return str ? MP_OBJ_NEW_QSTR(qstr_from_str(str)) : mp_const_none;
}

/* Calls the script's input() or motion() for each waiting event */
static void dispatch_events(void)
{
	struct script_event event;

	if (in_input) {
		return;
	}
	while (script_next_event(&event)) {
		mp_obj_t fun = get_global(event.motion ? MP_QSTR_motion : MP_QSTR_input);
		mp_obj_t args[3] = {str_or_none(event.name)};
		size_t n_args = 2;
		nlr_buf_t nlr;

		if (fun == MP_OBJ_NULL) {
			continue;
		}
		if (event.motion) {
			args[1] = str_or_none(event.detail);
		} else {
			args[1] = mp_obj_new_bool(event.pressed);
			args[2] = mp_obj_new_float(event.seconds);
			n_args = 3;
		}

		/* the script may catch the exception, so always reset in_input */
		in_input = true;
		if (nlr_push(&nlr) == 0) {
			call(fun, n_args, args);
			nlr_pop();
			in_input = false;
		} else {
			in_input = false;
			nlr_jump(nlr.ret_val);
		}
		check_stop();
	}
}

/* sleeps until the deadline while handling events */
static void wait_until(int64_t deadline)
{
	do {
		check_stop();
		dispatch_events();
	} while (script_wait(deadline));
}

void mp_hal_delay_ms(mp_uint_t ms)
{
	wait_until(k_uptime_get() + MAX((mp_int_t)ms, 0));
}

void mp_hal_delay_us(mp_uint_t us)
{
	if (us >= USEC_PER_MSEC) {
		mp_hal_delay_ms(us / USEC_PER_MSEC);
	}
	k_busy_wait(us % USEC_PER_MSEC);
}

/* ---- global functions ---- */

/* rgb(r, g, b): channels 0..255, clamped */
static mp_obj_t py_rgb(size_t n_args, const mp_obj_t *args)
{
	return new_color(color_args(n_args, args));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(py_rgb_obj, 1, 3, py_rgb);

/* hsv(h, s, v): h wraps around at 1, s and v are 0..1 and default to 1 */
static mp_obj_t py_hsv(size_t n_args, const mp_obj_t *args)
{
	return new_color(script_hsv(mp_obj_get_float(args[0]), arg_or(n_args, args, 1, 1),
				    arg_or(n_args, args, 2, 1)));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(py_hsv_obj, 1, 3, py_hsv);

/* mix(a, b, t): from colour a at t = 0 to b at t = 1 */
static mp_obj_t py_mix(mp_obj_t a, mp_obj_t b, mp_obj_t t)
{
	return new_color(script_mix(get_color(a), get_color(b), mp_obj_get_float(t)));
}
static MP_DEFINE_CONST_FUN_OBJ_3(py_mix_obj, py_mix);

/* dim(c, f): c with every channel times f */
static mp_obj_t py_dim(mp_obj_t c, mp_obj_t f)
{
	return new_color(script_dim(get_color(c), mp_obj_get_float(f)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(py_dim_obj, py_dim);

/* split(c): (r, g, b) */
static mp_obj_t py_split(mp_obj_t obj)
{
	struct led_rgb c = get_color(obj);
	mp_obj_t rgb[] = {
		MP_OBJ_NEW_SMALL_INT(c.r),
		MP_OBJ_NEW_SMALL_INT(c.g),
		MP_OBJ_NEW_SMALL_INT(c.b),
	};

	return mp_obj_new_tuple(ARRAY_SIZE(rgb), rgb);
}
static MP_DEFINE_CONST_FUN_OBJ_1(py_split_obj, py_split);

/* sleep(ms) */
static mp_obj_t py_sleep(mp_obj_t ms)
{
	wait_until(k_uptime_get() + MAX((int64_t)mp_obj_get_float(ms), 0));
	return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(py_sleep_obj, py_sleep);

/* millis(): milliseconds since the script started */
static mp_obj_t py_millis(void)
{
	return mp_obj_new_int((mp_int_t)script_millis());
}
static MP_DEFINE_CONST_FUN_OBJ_0(py_millis_obj, py_millis);

/* now(): seconds since the script started */
static mp_obj_t py_now(void)
{
	return mp_obj_new_float(script_millis() / 1000.0f);
}
static MP_DEFINE_CONST_FUN_OBJ_0(py_now_obj, py_now);

/* wave(x): a sine from 0 to 1 and back, once per 1 of x, starting at 0 */
static mp_obj_t py_wave(mp_obj_t x)
{
	return mp_obj_new_float(script_wave(mp_obj_get_float(x)));
}
static MP_DEFINE_CONST_FUN_OBJ_1(py_wave_obj, py_wave);

/* tri(x): like wave() but in straight lines */
static mp_obj_t py_tri(mp_obj_t x)
{
	return mp_obj_new_float(script_tri(mp_obj_get_float(x)));
}
static MP_DEFINE_CONST_FUN_OBJ_1(py_tri_obj, py_tri);

/* clamp(x, lo, hi), lo and hi default to 0 and 1 */
static mp_obj_t py_clamp(size_t n_args, const mp_obj_t *args)
{
	float x = mp_obj_get_float(args[0]);
	float lo = arg_or(n_args, args, 1, 0);
	float hi = arg_or(n_args, args, 2, 1);

	return mp_obj_new_float(x < lo ? lo : x > hi ? hi : x);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(py_clamp_obj, 1, 3, py_clamp);

/* lerp(a, b, t) */
static mp_obj_t py_lerp(mp_obj_t a_obj, mp_obj_t b_obj, mp_obj_t t)
{
	float a = mp_obj_get_float(a_obj);

	return mp_obj_new_float(a + (mp_obj_get_float(b_obj) - a) * mp_obj_get_float(t));
}
static MP_DEFINE_CONST_FUN_OBJ_3(py_lerp_obj, py_lerp);

/* accel(): (x, y, z) in g, None without an accelerometer */
static mp_obj_t py_accel(void)
{
	float g[3];

	if (accel_read(g) < 0) {
		return mp_const_none;
	}
	mp_obj_t xyz[] = {
		mp_obj_new_float(g[0]),
		mp_obj_new_float(g[1]),
		mp_obj_new_float(g[2]),
	};
	return mp_obj_new_tuple(ARRAY_SIZE(xyz), xyz);
}
static MP_DEFINE_CONST_FUN_OBJ_0(py_accel_obj, py_accel);

/*
 * sound(): vibration above 30 Hz in mg RMS since the last call, None without an
 * accelerometer. The first call starts listening.
 */
static mp_obj_t py_sound(void)
{
	float mg;

	return script_sound(&mg) < 0 ? mp_const_none : mp_obj_new_float(mg);
}
static MP_DEFINE_CONST_FUN_OBJ_0(py_sound_obj, py_sound);

/* ---- the led object ---- */

typedef struct {
	mp_obj_base_t base;
	/* positions from 0 to 1, by LED number */
	mp_obj_t x;
	mp_obj_t y;
} led_obj_t;

/* led.set(i, c) or led.set(i, r, g, b) */
static mp_obj_t led_set(size_t n_args, const mp_obj_t *args)
{
	int i = get_led(args[1]);

	script_canvas[i] = color_args(n_args - 2, &args[2]);
	return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(led_set_obj, 3, 5, led_set);

/* led.add(i, c) or led.add(i, r, g, b): adds to the LED's colour */
static mp_obj_t led_add(size_t n_args, const mp_obj_t *args)
{
	int i = get_led(args[1]);

	script_add(i, color_args(n_args - 2, &args[2]));
	return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(led_add_obj, 3, 5, led_add);

/* led.get(i): the colour as a packed integer */
static mp_obj_t led_get(mp_obj_t self, mp_obj_t i)
{
	ARG_UNUSED(self);
	return new_color(script_canvas[get_led(i)]);
}
static MP_DEFINE_CONST_FUN_OBJ_2(led_get_obj, led_get);

/* led.fill(c) or led.fill(r, g, b) */
static mp_obj_t led_fill(size_t n_args, const mp_obj_t *args)
{
	script_fill(color_args(n_args - 1, &args[1]));
	return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(led_fill_obj, 2, 4, led_fill);

static mp_obj_t led_clear(mp_obj_t self)
{
	ARG_UNUSED(self);
	script_fill((struct led_rgb){0});
	return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(led_clear_obj, led_clear);

/* led.fade(f): multiplies every LED by f */
static mp_obj_t led_fade(mp_obj_t self, mp_obj_t f)
{
	ARG_UNUSED(self);
	script_fade(mp_obj_get_float(f));
	return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(led_fade_obj, led_fade);

/* led.rotate(n): moves every colour n LEDs further along the chain */
static mp_obj_t led_rotate(size_t n_args, const mp_obj_t *args)
{
	script_rotate(n_args > 1 ? mp_obj_get_int(args[1]) : 1);
	return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(led_rotate_obj, 1, 2, led_rotate);

/* led.show(): displays the current picture */
static mp_obj_t led_show(mp_obj_t self)
{
	ARG_UNUSED(self);
	check_stop();
	script_show();
	return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(led_show_obj, led_show);

static const mp_rom_map_elem_t led_locals_table[] = {
	{MP_ROM_QSTR(MP_QSTR_count), MP_ROM_INT(SCRIPT_LEDS)},
	{MP_ROM_QSTR(MP_QSTR_set), MP_ROM_PTR(&led_set_obj)},
	{MP_ROM_QSTR(MP_QSTR_add), MP_ROM_PTR(&led_add_obj)},
	{MP_ROM_QSTR(MP_QSTR_get), MP_ROM_PTR(&led_get_obj)},
	{MP_ROM_QSTR(MP_QSTR_fill), MP_ROM_PTR(&led_fill_obj)},
	{MP_ROM_QSTR(MP_QSTR_clear), MP_ROM_PTR(&led_clear_obj)},
	{MP_ROM_QSTR(MP_QSTR_fade), MP_ROM_PTR(&led_fade_obj)},
	{MP_ROM_QSTR(MP_QSTR_rotate), MP_ROM_PTR(&led_rotate_obj)},
	{MP_ROM_QSTR(MP_QSTR_show), MP_ROM_PTR(&led_show_obj)},
};
static MP_DEFINE_CONST_DICT(led_locals, led_locals_table);

static void led_attr(mp_obj_t self_in, qstr attr, mp_obj_t *dest)
{
	led_obj_t *self = MP_OBJ_TO_PTR(self_in);

	/* read only */
	if (dest[0] != MP_OBJ_NULL) {
		return;
	}
	if (attr == MP_QSTR_x) {
		dest[0] = self->x;
	} else if (attr == MP_QSTR_y) {
		dest[0] = self->y;
	} else {
		/* continue in led_locals */
		dest[1] = MP_OBJ_SENTINEL;
	}
}

/* led[i] and led[i] = c */
static mp_obj_t led_subscr(mp_obj_t self, mp_obj_t index, mp_obj_t value)
{
	if (value == MP_OBJ_NULL) {
		/* del is not supported */
		return MP_OBJ_NULL;
	}
	if (value == MP_OBJ_SENTINEL) {
		return led_get(self, index);
	}
	script_canvas[get_led(index)] = get_color(value);
	return mp_const_none;
}

static mp_obj_t led_unary_op(mp_unary_op_t op, mp_obj_t self)
{
	ARG_UNUSED(self);
	return op == MP_UNARY_OP_LEN ? MP_OBJ_NEW_SMALL_INT(SCRIPT_LEDS) : MP_OBJ_NULL;
}

static MP_DEFINE_CONST_OBJ_TYPE(led_type, MP_QSTR_led, MP_TYPE_FLAG_NONE, attr, led_attr, subscr,
				led_subscr, unary_op, led_unary_op, locals_dict, &led_locals);

static mp_obj_t new_positions(int axis)
{
	mp_obj_t positions[SCRIPT_LEDS];

	for (int i = 0; i < SCRIPT_LEDS; i++) {
		positions[i] = mp_obj_new_float(script_led_position[i][axis] / 255.0f);
	}
	return mp_obj_new_tuple(SCRIPT_LEDS, positions);
}

static const mp_rom_map_elem_t global_funcs[] = {
	{MP_ROM_QSTR(MP_QSTR_rgb), MP_ROM_PTR(&py_rgb_obj)},
	{MP_ROM_QSTR(MP_QSTR_hsv), MP_ROM_PTR(&py_hsv_obj)},
	{MP_ROM_QSTR(MP_QSTR_mix), MP_ROM_PTR(&py_mix_obj)},
	{MP_ROM_QSTR(MP_QSTR_dim), MP_ROM_PTR(&py_dim_obj)},
	{MP_ROM_QSTR(MP_QSTR_split), MP_ROM_PTR(&py_split_obj)},
	{MP_ROM_QSTR(MP_QSTR_sleep), MP_ROM_PTR(&py_sleep_obj)},
	{MP_ROM_QSTR(MP_QSTR_millis), MP_ROM_PTR(&py_millis_obj)},
	{MP_ROM_QSTR(MP_QSTR_now), MP_ROM_PTR(&py_now_obj)},
	{MP_ROM_QSTR(MP_QSTR_wave), MP_ROM_PTR(&py_wave_obj)},
	{MP_ROM_QSTR(MP_QSTR_tri), MP_ROM_PTR(&py_tri_obj)},
	{MP_ROM_QSTR(MP_QSTR_clamp), MP_ROM_PTR(&py_clamp_obj)},
	{MP_ROM_QSTR(MP_QSTR_lerp), MP_ROM_PTR(&py_lerp_obj)},
	{MP_ROM_QSTR(MP_QSTR_accel), MP_ROM_PTR(&py_accel_obj)},
	{MP_ROM_QSTR(MP_QSTR_sound), MP_ROM_PTR(&py_sound_obj)},
};

static void add_globals(void)
{
	mp_obj_t globals = MP_OBJ_FROM_PTR(&MP_STATE_VM(dict_main));

	for (size_t i = 0; i < ARRAY_SIZE(global_funcs); i++) {
		mp_obj_dict_store(globals, (mp_obj_t)global_funcs[i].key,
				  (mp_obj_t)global_funcs[i].value);
	}
	for (size_t i = 0; i < ARRAY_SIZE(script_colors); i++) {
		mp_obj_dict_store(globals, str_or_none(script_colors[i].name),
				  MP_OBJ_NEW_SMALL_INT(script_colors[i].value));
	}

	led_obj_t *led = mp_obj_malloc(led_obj_t, &led_type);

	led->x = new_positions(0);
	led->y = new_positions(1);
	mp_obj_dict_store(globals, MP_OBJ_NEW_QSTR(MP_QSTR_led), MP_OBJ_FROM_PTR(led));
}

/* ---- running scripts ---- */

/* the script being compiled, read in pieces to save memory */
static struct {
	struct fs_file_t file;
	bool open;
	uint8_t buf[256];
	size_t pos;
	size_t len;
} source;

static void source_close(void *data)
{
	ARG_UNUSED(data);
	if (source.open) {
		fs_close(&source.file);
		source.open = false;
	}
}

static mp_uint_t source_readbyte(void *data)
{
	ARG_UNUSED(data);
	if (source.pos == source.len) {
		ssize_t got = source.open ? fs_read(&source.file, source.buf, sizeof(source.buf)) : 0;

		if (got < 0) {
			mp_raise_OSError(-got);
		}
		source.pos = 0;
		source.len = got;
		if (got == 0) {
			return MP_READER_EOF;
		}
	}
	return source.buf[source.pos++];
}

static mp_obj_t compile_script(const char *path)
{
	const char *base = strrchr(path, '/');
	size_t size;
	int rc = script_read(path, NULL, SCRIPT_MAX_SIZE, &size);

	if (rc == -EFBIG) {
		mp_raise_msg_varg(&mp_type_ValueError,
				  MP_ERROR_TEXT("%s: empty or larger than %d bytes"), path,
				  SCRIPT_MAX_SIZE);
	}
	if (rc < 0) {
		mp_raise_OSError(-rc);
	}
	fs_file_t_init(&source.file);
	rc = fs_open(&source.file, path, FS_O_READ);
	if (rc < 0) {
		mp_raise_OSError(-rc);
	}
	source.open = true;
	source.pos = source.len = 0;

	mp_reader_t reader = {.readbyte = source_readbyte, .close = source_close};
	mp_lexer_t *lex = mp_lexer_new(qstr_from_str(base ? base + 1 : path), reader);
	qstr source_name = lex->source_name;
	mp_parse_tree_t tree = mp_parse(lex, MP_PARSE_FILE_INPUT);

	return mp_compile(&tree, source_name, false);
}

static int get_fps(void)
{
	mp_obj_t fps = get_global(MP_QSTR_fps);

	return fps == MP_OBJ_NULL ? SCRIPT_DEFAULT_FPS
				  : CLAMP((int)mp_obj_get_float(fps), 1, SCRIPT_MAX_FPS);
}

/* Runs the script, then calls its frame(t, dt) at the global fps if it has one */
static void run_script(mp_obj_t module)
{
	mp_call_function_0(module);

	int64_t last = k_uptime_get();
	mp_obj_t frame;

	while ((frame = get_global(MP_QSTR_frame)) != MP_OBJ_NULL) {
		int fps = get_fps();
		int64_t now = k_uptime_get();
		mp_obj_t args[] = {
			py_now(),
			mp_obj_new_float((now - last) / 1000.0f),
		};

		call(frame, ARRAY_SIZE(args), args);
		check_stop();
		script_show();

		last = now;
		/* always yield a little */
		wait_until(MAX(now + 1000 / fps, k_uptime_get() + 1));
	}
}

struct text_buffer {
	char text[160];
	size_t len;
};

static void append_text(void *data, const char *str, size_t len)
{
	struct text_buffer *buffer = data;

	len = MIN(len, sizeof(buffer->text) - 1 - buffer->len);
	memcpy(&buffer->text[buffer->len], str, len);
	buffer->len += len;
}

/* Formats an exception like "name.py:12: NameError: ..." */
static void format_exception(mp_obj_t exc, struct text_buffer *buffer)
{
	const mp_print_t print = {buffer, append_text};
	size_t n;
	size_t *values;

	mp_obj_exception_get_traceback(exc, &n, &values);
	/* file, line and function, innermost call first */
	if (n >= 3) {
		mp_printf(&print, "%q:%d: ", (qstr)values[0], (int)values[1]);
	}
	mp_obj_print_helper(&print, exc, PRINT_EXC);
}

static void report(const char *what, mp_obj_t exc)
{
	static struct text_buffer buffer;
	nlr_buf_t nlr;

	if (script_stopping()) {
		return;
	}
	memset(&buffer, 0, sizeof(buffer));
	/* an exception's __str__() can fail */
	if (nlr_push(&nlr) == 0) {
		format_exception(exc, &buffer);
		mp_obj_print_exception(&mp_plat_print, exc);
		nlr_pop();
	}
	script_failed(what, buffer.len ? buffer.text : "(exception cannot be printed)");
}

static bool is_exit(mp_obj_t exc)
{
	return mp_obj_is_subclass_fast(MP_OBJ_FROM_PTR(mp_obj_get_type(exc)),
				       MP_OBJ_FROM_PTR(&mp_type_SystemExit));
}

static void run(const char *path)
{
	const struct _thread_stack_info *stack = &k_current_get()->stack_info;
	volatile bool loaded = false;
	nlr_buf_t nlr;

	mp_cstack_init_with_top((char *)stack->start + stack->size, stack->size);
	gc_init(script_heap, script_heap + script_heap_size);
	mp_init();
	in_input = false;

	if (nlr_push(&nlr) == 0) {
		add_globals();
		mp_obj_t module = compile_script(path);

		loaded = true;
		script_loaded(0);
		run_script(module);
		nlr_pop();
		LOG_INF("%s finished", path);
	} else {
		mp_obj_t exc = MP_OBJ_FROM_PTR(nlr.ret_val);

		if (!is_exit(exc)) {
			report(loaded ? "error" : "load error", exc);
		}
		if (!loaded) {
			script_loaded(-EINVAL);
		}
	}
	/* still open if compiling failed */
	source_close(NULL);
	mp_deinit();
}

const struct script_engine python_engine = {.name = "Python", .run = run};
