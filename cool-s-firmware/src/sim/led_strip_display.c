/* LED strip drawn on a display, see diodes-delight,led-strip-display.yaml */
#define DT_DRV_COMPAT diodes_delight_led_strip_display

#include <math.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/display.h>
#include <zephyr/drivers/led_strip.h>
#include <zephyr/drivers/regulator.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "sim_host.h"

LOG_MODULE_REGISTER(led_strip_display);

#define REDRAW_US 16000
#define GAMMA 2.2f
/* how much brighter than the screen the LEDs are */
#define EXPOSURE 12.0f
/* share of the light that goes into the glow */
#define GLOW 0.25f
/* an LED that is off */
#define BODY 0.012f

#define LEDS DT_INST_PROP(0, chain_length)
#define WIDTH DT_PROP(DT_INST_PHANDLE(0, display), width)
#define HEIGHT DT_PROP(DT_INST_PHANDLE(0, display), height)
#define RADIUS DT_INST_PROP(0, led_radius)
#define REACH (3 * RADIUS)

static const struct device *const display = DEVICE_DT_GET(DT_INST_PHANDLE(0, display));
static const struct device *const supply = DEVICE_DT_GET_OR_NULL(DT_INST_PHANDLE(0, vin_supply));
static const uint16_t positions[][2] = {
#define POSITION(i, _) {DT_INST_PROP_BY_IDX(0, led_positions, UTIL_X2(i)), \
			DT_INST_PROP_BY_IDX(0, led_positions, UTIL_INC(UTIL_X2(i)))}
	LISTIFY(DT_INST_PROP(0, chain_length), POSITION, (,))
};
BUILD_ASSERT(DT_INST_PROP_LEN(0, led_positions) == 2 * LEDS, "Two coordinates per LED");

static struct led_rgb strip[LEDS];
static bool strip_fresh;
static struct k_spinlock lock;

/* Linear light. Integers, as floats are slow where the simulator is emulated. */
#define LIGHT_ONE BIT(20)
/* light by the distance from an LED's centre, in quarters of a pixel */
#define STEPS (4 * REACH + 1)
/* brightness of an LED, for a colour value of 1, and of its body */
static uint32_t shine[STEPS];
static uint32_t body[STEPS];
/* what the brightest colour of a pixel is multiplied with, for steps of 1/128 */
#define SCALE_STEP (LIGHT_ONE / 128)
#define SCALE_ONE 16
static uint16_t scales[64 * 128];
static uint8_t encoded[1024];

/* of each LED at each distance */
static uint32_t light[LEDS * STEPS][3];
static uint32_t colors[LEDS * STEPS];

/* the pixels that LEDs reach, with places in the tables above */
#define NONE UINT16_MAX
struct pixel {
	uint32_t index;
	uint16_t first;
	/* LEDs are too far apart for a third one */
	uint16_t second;
};
static struct pixel pixels[WIDTH * HEIGHT];
static size_t pixel_count;
static uint32_t screen[HEIGHT * WIDTH];

static void prepare(void)
{
	for (int i = 0; i < STEPS; i++) {
		float d = i / 4.0f / RADIUS;
		/* with a soft edge of a pixel */
		float inside = CLAMP((1 - d) * RADIUS + 0.5f, 0, 1);

		body[i] = inside * BODY * LIGHT_ONE + 0.5f;
		shine[i] = (inside * (1 - GLOW) + GLOW * powf(1 - d / 3, 2)) * EXPOSURE *
			   LIGHT_ONE / 255 + 0.5f;
	}
	for (size_t i = 0; i < ARRAY_SIZE(scales); i++) {
		float max = (i + 0.5f) / 128;

		/* levels off without changing the colour */
		scales[i] = (1 - expf(-max)) / max * (ARRAY_SIZE(encoded) - 1) * SCALE_ONE;
	}
	for (size_t i = 0; i < ARRAY_SIZE(encoded); i++) {
		encoded[i] = 255 * powf((float)i / (ARRAY_SIZE(encoded) - 1), 1 / GAMMA) + 0.5f;
	}
	for (int i = 0; i < WIDTH * HEIGHT; i++) {
		struct pixel p = {.index = i, .first = NONE, .second = NONE};

		screen[i] = 0xff000000;
		for (int led = 0; led < LEDS; led++) {
			int dx = i % WIDTH - positions[led][0];
			int dy = i / WIDTH - positions[led][1];
			int step = 4 * sqrtf(dx * dx + dy * dy) + 0.5f;

			if (step < STEPS) {
				p.second = p.first;
				p.first = led * STEPS + step;
			}
		}
		if (p.first != NONE) {
			pixels[pixel_count++] = p;
		}
	}
}

static uint32_t encode(uint32_t value, uint32_t scale)
{
	return encoded[MIN((value / 256) * scale / (LIGHT_ONE / 256 * SCALE_ONE),
			   ARRAY_SIZE(encoded) - 1)];
}

static uint32_t to_color(uint32_t r, uint32_t g, uint32_t b)
{
	uint32_t scale = scales[MIN(MAX(MAX(r, g), b) / SCALE_STEP, ARRAY_SIZE(scales) - 1)];

	return 0xff000000 | encode(r, scale) << 16 | encode(g, scale) << 8 | encode(b, scale);
}

static void draw(const struct led_rgb *leds)
{
	const struct display_buffer_descriptor desc = {
		.buf_size = sizeof(screen), .width = WIDTH, .height = HEIGHT, .pitch = WIDTH};

	for (int i = 0; i < LEDS * STEPS; i++) {
		struct led_rgb c = leds[i / STEPS];
		uint32_t *l = light[i];

		l[0] = body[i % STEPS] + c.r * shine[i % STEPS];
		l[1] = body[i % STEPS] + c.g * shine[i % STEPS];
		l[2] = body[i % STEPS] + c.b * shine[i % STEPS];
		colors[i] = to_color(l[0], l[1], l[2]);
	}
	for (size_t i = 0; i < pixel_count; i++) {
		struct pixel p = pixels[i];

		if (p.second == NONE) {
			screen[p.index] = colors[p.first];
		} else {
			const uint32_t *a = light[p.first], *b = light[p.second];

			screen[p.index] = to_color(a[0] + b[0], a[1] + b[1], a[2] + b[2]);
		}
	}

	int rc = display_write(display, 0, 0, &desc, screen);

	if (rc) {
		LOG_ERR("Could not draw: %d", rc);
	}
}

static void draw_thread(void *p1, void *p2, void *p3)
{
	struct led_rgb leds[LEDS];
	bool was_on = true;

	prepare();
	display_blanking_off(display);
	for (;;) {
		bool on = !supply || regulator_is_enabled(supply);
		k_spinlock_key_t key = k_spin_lock(&lock);
		bool fresh = strip_fresh;

		if (!on) {
			memset(strip, 0, sizeof(strip));
		}
		memcpy(leds, strip, sizeof(leds));
		strip_fresh = false;
		k_spin_unlock(&lock, key);

		long long start = sim_host_time();

		if (on != was_on || (on && fresh)) {
			draw(leds);
		}
		was_on = on;
		/* fewer pictures where they take long, all badges wait for them */
		k_sleep(K_USEC(MAX(REDRAW_US, 6 * (sim_host_time() - start))));
	}
}
K_THREAD_DEFINE(led_strip_display, 4096, draw_thread, NULL, NULL, NULL, 0, 0, 0);

static int update_rgb(const struct device *dev, struct led_rgb *pixels, size_t num_pixels)
{
	ARG_UNUSED(dev);
	k_spinlock_key_t key = k_spin_lock(&lock);

	memcpy(strip, pixels, MIN(num_pixels, (size_t)LEDS) * sizeof(*pixels));
	strip_fresh = true;
	k_spin_unlock(&lock, key);
	return 0;
}

static size_t length(const struct device *dev)
{
	ARG_UNUSED(dev);
	return LEDS;
}

static int init(const struct device *dev)
{
	ARG_UNUSED(dev);
	return device_is_ready(display) ? 0 : -ENODEV;
}

static DEVICE_API(led_strip, api) = {
	.update_rgb = update_rgb,
	.length = length,
};

DEVICE_DT_INST_DEFINE(0, init, NULL, NULL, NULL, POST_KERNEL, CONFIG_LED_STRIP_INIT_PRIORITY, &api);
