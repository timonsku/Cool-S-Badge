/* See accel.h */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/device.h>

#include "accel.h"

#ifdef CONFIG_BADGE_ACCEL

#include <math.h>
#include <string.h>

#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/init.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>

#include <lis2dw12_reg.h>

#include "beat.h"
#include "script.h"

LOG_MODULE_REGISTER(accel, LOG_LEVEL_INF);

#define ACCEL_NODE DT_ALIAS(accel0)

static const struct device *const accel = DEVICE_DT_GET(ACCEL_NODE);

static bool listening_read(float g[3]);

int accel_read(float g[3])
{
	struct sensor_value v[3];
	int rc;

	if (!device_is_ready(accel)) {
		return -ENODEV;
	}
	if (listening_read(g)) {
		return 0;
	}
	rc = sensor_sample_fetch_chan(accel, SENSOR_CHAN_ACCEL_XYZ);
	if (rc == 0) {
		rc = sensor_channel_get(accel, SENSOR_CHAN_ACCEL_XYZ, v);
	}
	if (rc) {
		return rc;
	}
	/* The sensor is mounted rotated, convert to the badge's axes and to g */
	const float scale = 1000000.f / SENSOR_G;

	g[0] = sensor_value_to_float(&v[1]) * scale;
	g[1] = -sensor_value_to_float(&v[0]) * scale;
	g[2] = sensor_value_to_float(&v[2]) * scale;
	return 0;
}

/*
 * ---- events ----
 * Zephyr's driver does not support all of the events, so they are set up
 * directly through ST's library. All are latched and routed to INT1.
 *
 * The defaults are commented with their values at 2 g and 400 Hz.
 */
const struct param_range accel_param_ranges[ACCEL_PARAMS] = {
	[ACCEL_SET_TAP_X] = {0, 31, 9},            /* 562 mg */
	[ACCEL_SET_TAP_Y] = {0, 31, 9},
	[ACCEL_SET_TAP_Z] = {0, 31, 9},
	[ACCEL_SET_TAP_SHOCK] = {0, 3, 3},         /* 60 ms */
	[ACCEL_SET_TAP_QUIET] = {0, 3, 3},         /* 30 ms */
	[ACCEL_SET_TAP_LATENCY] = {0, 15, 7},      /* 560 ms */
	[ACCEL_SET_ORIENTATION] = {0, 3, 2},       /* 60 degrees */
	[ACCEL_SET_FREEFALL] = {0, 7, 3},          /* 312 mg */
	[ACCEL_SET_FREEFALL_TIME] = {0, 63, 12},   /* 30 ms */
	[ACCEL_SET_JOLT] = {1, 63, 2},             /* 62.5 mg */
	[ACCEL_SET_JOLT_TIME] = {0, 3, 0},         /* one sample */
	[ACCEL_SET_STILL_TIME] = {0, 15, 4},       /* 5.1 s */
};

static uint8_t params[ACCEL_PARAMS];
K_MUTEX_DEFINE(params_lock);
/* minimum time between reads of INT1 */
#define READ_INTERVAL K_MSEC(20)
#define JOLT_INTERVAL_MS 200

static const struct i2c_dt_spec bus = I2C_DT_SPEC_GET(ACCEL_NODE);
static const struct gpio_dt_spec int1 = GPIO_DT_SPEC_GET(ACCEL_NODE, irq_gpios);

static int32_t reg_read(void *handle, uint8_t reg, uint8_t *data, uint16_t len)
{
	ARG_UNUSED(handle);
	return i2c_burst_read_dt(&bus, reg, data, len);
}

static int32_t reg_write(void *handle, uint8_t reg, const uint8_t *data, uint16_t len)
{
	ARG_UNUSED(handle);
	return i2c_burst_write_dt(&bus, reg, data, len);
}

static const stmdev_ctx_t ctx = {.read_reg = reg_read, .write_reg = reg_write};

/* The system's work queue could hold up a beat */
static K_THREAD_STACK_DEFINE(queue_stack, 2048);
static struct k_work_q queue;

static atomic_t side = ATOMIC_INIT(ACCEL_SIDE_TOP);
static atomic_t moving = ATOMIC_INIT(1);
static bool events_ready;
static int64_t last_jolt;
/* time of the last single tap, INT64_MIN for none */
static int64_t last_tap = INT64_MIN;
static struct gpio_callback int1_cb;

static void read_events(struct k_work *work);
static void rearm(struct k_work *work);
static K_WORK_DEFINE(read_work, read_events);
static K_WORK_DELAYABLE_DEFINE(rearm_work, rearm);

static void int1_handler(const struct device *port, struct gpio_callback *cb, uint32_t pins)
{
	ARG_UNUSED(port);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);
	gpio_pin_interrupt_configure_dt(&int1, GPIO_INT_DISABLE);
	k_work_submit_to_queue(&queue, &read_work);
}

static atomic_t powered_off;

static void rearm(struct k_work *work)
{
	ARG_UNUSED(work);
	if (atomic_get(&powered_off)) {
		return;
	}
	gpio_pin_interrupt_configure_dt(&int1, GPIO_INT_LEVEL_ACTIVE);
}

/* sensor x and y are swapped on the badge */
static enum accel_axis tap_axis(const lis2dw12_tap_src_t *tap)
{
	return tap->z_tap ? ACCEL_AXIS_Z : tap->x_tap ? ACCEL_AXIS_Y : ACCEL_AXIS_X;
}

static int sixd_side(const lis2dw12_sixd_src_t *sixd)
{
	return sixd->xl ? ACCEL_SIDE_TOP : sixd->xh ? ACCEL_SIDE_BOTTOM :
	       sixd->yh ? ACCEL_SIDE_RIGHT : sixd->yl ? ACCEL_SIDE_LEFT :
	       sixd->zh ? ACCEL_SIDE_FRONT : sixd->zl ? ACCEL_SIDE_BACK : -1;
}

/* converts samples to milliseconds */
static int64_t samples_ms(uint32_t samples)
{
	return samples * 1000 / DT_PROP(ACCEL_NODE, odr);
}

/*
 * Whether this tap makes a double tap with the one before. The LIS2DW12's own
 * detection does not work here, as reading TAP_SRC for the first tap resets it.
 */
static bool second_tap(void)
{
	k_mutex_lock(&params_lock, K_FOREVER);
	uint8_t shock = params[ACCEL_SET_TAP_SHOCK];
	uint8_t quiet = params[ACCEL_SET_TAP_QUIET];
	uint8_t latency = params[ACCEL_SET_TAP_LATENCY];
	k_mutex_unlock(&params_lock);

	int64_t now = k_uptime_get();

	if (last_tap != INT64_MIN) {
		int64_t gap = now - last_tap;

		if (gap <= samples_ms((shock ? 8 * shock : 4) + (quiet ? 4 * quiet : 2))) {
			return false;
		}
		if (gap <= samples_ms(latency ? 32 * latency : 16)) {
			return true;
		}
	}
	last_tap = now;
	return false;
}

static void read_events(struct k_work *work)
{
	ARG_UNUSED(work);
	lis2dw12_all_sources_t src;

	/*
	 * Reading a source register clears its flags in ALL_INT_SRC, so each flag is
	 * taken from STATUS_DUP or its own register instead.
	 */
	if (lis2dw12_all_sources_get(&ctx, &src) != 0) {
		LOG_WRN("Could not read the events");
		k_work_schedule_for_queue(&queue, &rearm_work, K_MSEC(500));
		return;
	}

	bool single = src.status_dup.single_tap || src.tap_src.single_tap;
	bool twice = src.status_dup.double_tap || src.tap_src.double_tap;

	if (single) {
		script_motion(ACCEL_TAP, tap_axis(&src.tap_src));
		twice |= second_tap();
	}
	if (twice) {
		last_tap = INT64_MIN;
		script_motion(ACCEL_DOUBLE_TAP, tap_axis(&src.tap_src));
	}
	if (src.status_dup.ff_ia || src.wake_up_src.ff_ia) {
		script_motion(ACCEL_FREEFALL, 0);
	}
	if (src.wake_up_src.wu_ia && k_uptime_get() - last_jolt >= JOLT_INTERVAL_MS) {
		last_jolt = k_uptime_get();
		script_motion(ACCEL_JOLT, 0);
	}
	bool now_moving = !(src.status_dup.sleep_state_ia || src.wake_up_src.sleep_state_ia);

	if (atomic_set(&moving, now_moving) != now_moving) {
		script_motion(now_moving ? ACCEL_MOVING : ACCEL_STILL, 0);
	}
	if (src.status_dup._6d_ia || src.sixd_src._6d_ia) {
		int now = sixd_side(&src.sixd_src);

		if (now >= 0 && atomic_set(&side, now) != now) {
			script_motion(ACCEL_ORIENTATION, now);
		}
	}

	k_work_schedule_for_queue(&queue, &rearm_work, READ_INTERVAL);
}

/* the side facing up, until the first 6D event */
static void initial_side(void)
{
	float g[3];

	if (accel_read(g) != 0) {
		return;
	}
	int axis = 0;

	for (int i = 1; i < 3; i++) {
		if (fabsf(g[i]) > fabsf(g[axis])) {
			axis = i;
		}
	}
	static const enum accel_side up[3][2] = {
		{ACCEL_SIDE_RIGHT, ACCEL_SIDE_LEFT},
		{ACCEL_SIDE_TOP, ACCEL_SIDE_BOTTOM},
		{ACCEL_SIDE_FRONT, ACCEL_SIDE_BACK},
	};
	atomic_set(&side, up[axis][g[axis] < 0]);
}

/* Current data rate in Hz */
static uint16_t rate = DT_PROP(ACCEL_NODE, odr);

/* Writes the settings to the sensor, with times scaled to the data rate */
static int32_t apply_params(void)
{
	static const uint8_t times[] = {
		ACCEL_SET_TAP_SHOCK, ACCEL_SET_TAP_QUIET, ACCEL_SET_TAP_LATENCY,
		ACCEL_SET_FREEFALL_TIME, ACCEL_SET_JOLT_TIME, ACCEL_SET_STILL_TIME,
	};
	uint8_t p[ACCEL_PARAMS];
	int32_t rc = 0;

	k_mutex_lock(&params_lock, K_FOREVER);
	memcpy(p, params, sizeof(p));
	k_mutex_unlock(&params_lock);
	for (size_t i = 0; i < ARRAY_SIZE(times); i++) {
		uint32_t scaled = p[times[i]] * rate / DT_PROP(ACCEL_NODE, odr);

		p[times[i]] = MIN(scaled, accel_param_ranges[times[i]].max);
	}

	/* sensor x and y are swapped on the badge */
	rc |= lis2dw12_tap_threshold_x_set(&ctx, p[ACCEL_SET_TAP_Y]);
	rc |= lis2dw12_tap_threshold_y_set(&ctx, p[ACCEL_SET_TAP_X]);
	rc |= lis2dw12_tap_threshold_z_set(&ctx, p[ACCEL_SET_TAP_Z]);
	rc |= lis2dw12_tap_detection_on_x_set(&ctx, p[ACCEL_SET_TAP_Y] > 0);
	rc |= lis2dw12_tap_detection_on_y_set(&ctx, p[ACCEL_SET_TAP_X] > 0);
	rc |= lis2dw12_tap_detection_on_z_set(&ctx, p[ACCEL_SET_TAP_Z] > 0);
	rc |= lis2dw12_tap_shock_set(&ctx, p[ACCEL_SET_TAP_SHOCK]);
	rc |= lis2dw12_tap_quiet_set(&ctx, p[ACCEL_SET_TAP_QUIET]);
	rc |= lis2dw12_tap_dur_set(&ctx, p[ACCEL_SET_TAP_LATENCY]);
	rc |= lis2dw12_6d_threshold_set(&ctx, p[ACCEL_SET_ORIENTATION]);
	rc |= lis2dw12_ff_threshold_set(&ctx, (lis2dw12_ff_ths_t)p[ACCEL_SET_FREEFALL]);
	rc |= lis2dw12_ff_dur_set(&ctx, p[ACCEL_SET_FREEFALL_TIME]);
	rc |= lis2dw12_wkup_threshold_set(&ctx, p[ACCEL_SET_JOLT]);
	rc |= lis2dw12_wkup_dur_set(&ctx, p[ACCEL_SET_JOLT_TIME]);
	rc |= lis2dw12_act_sleep_dur_set(&ctx, p[ACCEL_SET_STILL_TIME]);
	return rc;
}

static void configure(struct k_work *work)
{
	ARG_UNUSED(work);
	if (events_ready && apply_params() != 0) {
		LOG_ERR("Could not change the motion settings");
	}
}
static K_WORK_DEFINE(configure_work, configure);

void accel_configure(const uint8_t values[ACCEL_PARAMS])
{
	k_mutex_lock(&params_lock, K_FOREVER);
	memcpy(params, values, sizeof(params));
	k_mutex_unlock(&params_lock);
	k_work_submit_to_queue(&queue, &configure_work);
}

uint16_t accel_rate(void)
{
	return DT_PROP(ACCEL_NODE, odr);
}

/*
 * ---- listening ----
 * Measures sound as vibration. The sensor samples at its fastest rate into its
 * FIFO, and the high-passed samples are summed up as an RMS level. accel_read()
 * uses these samples too, as reading the output registers would disturb the FIFO.
 */
#define LISTEN_RATE BEAT_RATE
#define LISTEN_READ_US 10000
/* as long as any hit could be a beat */
#define HIT_READ_US 2500
/* 1 LSB of the left-justified 14-bit samples at 2 g, in mg */
#define LSB_MG (0.244f / 4)
/* 30 Hz high-pass, exp(-2 pi 30 / 1600) */
#define HIGH_PASS 0.889f
#define FIFO_DEPTH 32

/* enum accel_listen */
static atomic_t listening;
static atomic_t listen_wanted;
static struct k_spinlock listen_lock;
/* under listen_lock */
static float latest_g[3];
static float energy;
static uint32_t energy_samples;
static float last_level;
/* the first sample after starting the FIFO is invalid */
static bool skip_first;
/* the high-pass filters have been initialised */
static bool primed;
/* uptime in ticks of the first and the last read, and the samples between them */
static int64_t first_read;
static int64_t last_read;
static uint32_t samples_read;
/* uptime in ticks to report the next beat at, INT64_MAX if none is expected */
static int64_t beat_at;

static void listen_read(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(listen_work, listen_read);

static void measure_sound(int16_t raw[][3], uint8_t count)
{
	static float prev[3], high[3];
	float sum = 0.f;
	float mean[3] = {0};

	for (uint8_t i = 0; i < count; i++) {
		for (int a = 0; a < 3; a++) {
			float mg = (int16_t)sys_le16_to_cpu(raw[i][a]) * LSB_MG;

			if (!primed) {
				prev[a] = mg;
				high[a] = 0.f;
			}
			high[a] = HIGH_PASS * (high[a] + mg - prev[a]);
			prev[a] = mg;
			sum += high[a] * high[a];
			mean[a] += mg;
		}
		primed = true;
	}

	k_spinlock_key_t key = k_spin_lock(&listen_lock);

	/* sensor x and y are swapped on the badge */
	latest_g[0] = mean[1] / count / 1000.f;
	latest_g[1] = -mean[0] / count / 1000.f;
	latest_g[2] = mean[2] / count / 1000.f;
	energy += sum;
	energy_samples += count;
	k_spin_unlock(&listen_lock, key);
}

static int64_t us_to_ticks(int32_t us)
{
	return (int64_t)us * CONFIG_SYS_CLOCK_TICKS_PER_SEC / USEC_PER_SEC;
}

static void report_beat(void)
{
	float period = beat_take();
	/* the sensor's clock is only roughly at its nominal rate */
	float seconds = k_ticks_to_us_floor64(last_read - first_read) / (float)USEC_PER_SEC;

	script_beat(period > 0 ? 60 * samples_read / seconds / period : 0);
	beat_at = INT64_MAX;
}

/* Takes the samples read at that uptime in ticks */
static void find_beat(const int16_t (*raw)[3], uint8_t count, int64_t at, bool overrun)
{
	if (overrun) {
		int32_t lost = k_ticks_to_us_floor32(at - last_read) / (USEC_PER_SEC / LISTEN_RATE) -
			       FIFO_DEPTH;

		/* they still count as time */
		for (int32_t i = 0; i < MIN(lost, LISTEN_RATE); i++) {
			beat_feed(raw, 1);
			samples_read++;
		}
	}
	last_read = at;
	if (first_read == 0) {
		first_read = at;
		samples_read = 0;
	} else {
		samples_read += count;
	}
	if (samples_read > 600 * LISTEN_RATE) {
		/* the last minutes are enough */
		first_read += (at - first_read) / 2;
		samples_read /= 2;
	}
	beat_feed(raw, count);

	int32_t due = beat_due();

	beat_at = INT64_MAX;
	if (due != BEAT_NONE) {
		/* early enough for the LEDs to change on the beat */
		beat_at = at + us_to_ticks(due * (int32_t)(USEC_PER_SEC / LISTEN_RATE) -
					   (int32_t)script_beat_delay());
		if (k_uptime_ticks() >= beat_at) {
			report_beat();
		}
	}
}

static void listen_read(struct k_work *work)
{
	ARG_UNUSED(work);
	enum accel_listen what = atomic_get(&listening);
	lis2dw12_fifo_samples_t fifo;
	int16_t raw[FIFO_DEPTH][3];

	if (what == ACCEL_LISTEN_OFF) {
		return;
	}

	int64_t at = k_uptime_ticks();
	int64_t next = at + us_to_ticks(LISTEN_READ_US);

	if (what == ACCEL_LISTEN_BEAT && at >= beat_at) {
		report_beat();
	}
	if (lis2dw12_read_reg(&ctx, LIS2DW12_FIFO_SAMPLES, (uint8_t *)&fifo, 1) == 0) {
		uint8_t count = MIN(fifo.diff, FIFO_DEPTH);
		uint8_t first = skip_first;

		if (count > first && reg_read(NULL, LIS2DW12_OUT_X_L, (uint8_t *)raw, count * 6) == 0) {
			skip_first = false;
			measure_sound(&raw[first], count - first);
			if (what == ACCEL_LISTEN_BEAT) {
				find_beat(&raw[first], count - first, at, fifo.fifo_ovr);
			}
		}
	}
	if (what == ACCEL_LISTEN_BEAT) {
		next = beat_at == INT64_MAX ? at + us_to_ticks(HIT_READ_US) : MIN(next, beat_at);
	}
	k_work_schedule_for_queue(&queue, &listen_work, K_TIMEOUT_ABS_TICKS(next));
}

static void listen_switch(struct k_work *work)
{
	ARG_UNUSED(work);
	enum accel_listen what = atomic_get(&listen_wanted);
	enum accel_listen before = atomic_get(&listening);
	int32_t rc = 0;

	if (!events_ready || what == before) {
		return;
	}
	if (what == ACCEL_LISTEN_BEAT) {
		beat_reset();
		beat_at = INT64_MAX;
		first_read = 0;
		last_read = k_uptime_ticks();
	}
	if (before != ACCEL_LISTEN_OFF && what != ACCEL_LISTEN_OFF) {
		atomic_set(&listening, what);
		return;
	}
	if (what != ACCEL_LISTEN_OFF) {
		float g[3];

		if (accel_read(g) == 0) {
			k_spinlock_key_t key = k_spin_lock(&listen_lock);

			memcpy(latest_g, g, sizeof(g));
			energy = 0.f;
			energy_samples = 0;
			last_level = 0.f;
			k_spin_unlock(&listen_lock, key);
		}
		atomic_set(&listening, what);
		rate = LISTEN_RATE;
		skip_first = true;
		primed = false;
		rc |= lis2dw12_power_mode_set(&ctx, LIS2DW12_HIGH_PERFORMANCE_LOW_NOISE);
		rc |= lis2dw12_data_rate_set(&ctx, LIS2DW12_XL_ODR_1k6Hz);
		rc |= apply_params();
		rc |= lis2dw12_fifo_mode_set(&ctx, LIS2DW12_STREAM_MODE);
		k_work_schedule_for_queue(&queue, &listen_work, K_USEC(LISTEN_READ_US));
		LOG_INF("Listening at %d Hz", LISTEN_RATE);
	} else {
		k_work_cancel_delayable(&listen_work);
		rate = DT_PROP(ACCEL_NODE, odr);
		rc |= lis2dw12_fifo_mode_set(&ctx, LIS2DW12_BYPASS_MODE);
		rc |= lis2dw12_data_rate_set(&ctx, LIS2DW12_XL_ODR_400Hz);
		rc |= lis2dw12_power_mode_set(&ctx, LIS2DW12_HIGH_PERFORMANCE);
		rc |= apply_params();
		atomic_set(&listening, ACCEL_LISTEN_OFF);
		LOG_INF("Stopped listening");
	}
	if (rc != 0) {
		LOG_ERR("Could not switch listening");
	}
}
static K_WORK_DEFINE(listen_switch_work, listen_switch);

BUILD_ASSERT(DT_PROP(ACCEL_NODE, odr) == 400 && DT_PROP(ACCEL_NODE, power_mode) == 4 &&
	     !DT_PROP(ACCEL_NODE, low_noise), "listen_switch() goes back to these");

static bool listening_read(float g[3])
{
	if (atomic_get(&listening) == ACCEL_LISTEN_OFF) {
		return false;
	}
	k_spinlock_key_t key = k_spin_lock(&listen_lock);

	memcpy(g, latest_g, sizeof(latest_g));
	k_spin_unlock(&listen_lock, key);
	return true;
}

void accel_listen(enum accel_listen what)
{
	atomic_set(&listen_wanted, what);
	k_work_submit_to_queue(&queue, &listen_switch_work);
}

int accel_sound(float *mg)
{
	if (!events_ready) {
		return -ENODEV;
	}
	k_spinlock_key_t key = k_spin_lock(&listen_lock);

	if (energy_samples > 0) {
		last_level = sqrtf(energy / energy_samples);
		energy = 0.f;
		energy_samples = 0;
	}
	*mg = last_level;
	k_spin_unlock(&listen_lock, key);
	return 0;
}

static int setup_events(void)
{
	for (int i = 0; i < ACCEL_PARAMS; i++) {
		params[i] = accel_param_ranges[i].def;
	}

	lis2dw12_ctrl4_int1_pad_ctrl_t int1_route;
	lis2dw12_ctrl5_int2_pad_ctrl_t int2_route;
	int32_t rc = 0;

	if (!device_is_ready(accel) || !i2c_is_ready_dt(&bus) || !gpio_is_ready_dt(&int1)) {
		LOG_ERR("Accelerometer not ready, no motion events");
		return 0;
	}

	rc |= lis2dw12_int_notification_set(&ctx, LIS2DW12_INT_LATCHED);
	rc |= lis2dw12_tap_mode_set(&ctx, LIS2DW12_BOTH_SINGLE_DOUBLE);
	rc |= apply_params();
	/* stationary detection, without lowering the data rate */
	rc |= lis2dw12_act_mode_set(&ctx, LIS2DW12_DETECT_STAT_MOTION);

	/* INT2 is not connected */
	rc |= lis2dw12_all_on_int1_set(&ctx, PROPERTY_ENABLE);
	rc |= lis2dw12_pin_int2_route_get(&ctx, &int2_route);
	int2_route.int2_sleep_chg = PROPERTY_ENABLE;
	rc |= lis2dw12_pin_int2_route_set(&ctx, &int2_route);
	/* must be last, it turns the event interrupts on */
	rc |= lis2dw12_pin_int1_route_get(&ctx, &int1_route);
	int1_route.int1_tap = PROPERTY_ENABLE;
	int1_route.int1_single_tap = PROPERTY_ENABLE;
	int1_route.int1_ff = PROPERTY_ENABLE;
	int1_route.int1_wu = PROPERTY_ENABLE;
	int1_route.int1_6d = PROPERTY_ENABLE;
	rc |= lis2dw12_pin_int1_route_set(&ctx, &int1_route);
	if (rc != 0) {
		LOG_ERR("Could not set up the motion events");
		return 0;
	}

	initial_side();

	k_work_queue_init(&queue);
	k_work_queue_start(&queue, queue_stack, K_THREAD_STACK_SIZEOF(queue_stack), K_PRIO_PREEMPT(0),
			   &(struct k_work_queue_config){.name = "accel"});

	if (gpio_pin_configure_dt(&int1, GPIO_INPUT) != 0) {
		LOG_ERR("Could not configure INT1");
		return 0;
	}
	gpio_init_callback(&int1_cb, int1_handler, BIT(int1.pin));
	gpio_add_callback_dt(&int1, &int1_cb);
	gpio_pin_interrupt_configure_dt(&int1, GPIO_INT_LEVEL_ACTIVE);
	events_ready = true;
	return 0;
}

void accel_power_off(void)
{
	struct k_work_sync sync;

	if (!device_is_ready(accel)) {
		return;
	}
	/* not yet when USB woke the badge */
	if (events_ready) {
		atomic_set(&powered_off, 1);
		k_work_cancel_sync(&configure_work, &sync);
		k_work_cancel_sync(&listen_switch_work, &sync);
		k_work_cancel_delayable_sync(&listen_work, &sync);
		k_work_cancel_delayable_sync(&rearm_work, &sync);
		gpio_pin_interrupt_configure_dt(&int1, GPIO_INT_DISABLE);
		k_work_cancel_sync(&read_work, &sync);
	}
	if (lis2dw12_data_rate_set(&ctx, LIS2DW12_XL_ODR_OFF) != 0) {
		LOG_ERR("Could not turn the accelerometer off");
	}
}

/* after the sensor driver */
SYS_INIT(setup_events, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

bool accel_state(enum accel_side *now_side, bool *now_moving)
{
	if (!events_ready) {
		return false;
	}
	*now_side = atomic_get(&side);
	*now_moving = atomic_get(&moving);
	return true;
}

#else

int accel_read(float g[3])
{
	ARG_UNUSED(g);
	return -ENODEV;
}

uint16_t accel_rate(void)
{
	return 0;
}

void accel_configure(const uint8_t values[ACCEL_PARAMS])
{
	ARG_UNUSED(values);
}

bool accel_state(enum accel_side *side, bool *moving)
{
	ARG_UNUSED(side);
	ARG_UNUSED(moving);
	return false;
}

void accel_listen(enum accel_listen what)
{
	ARG_UNUSED(what);
}

int accel_sound(float *mg)
{
	ARG_UNUSED(mg);
	return -ENODEV;
}

void accel_power_off(void)
{
}

#endif
