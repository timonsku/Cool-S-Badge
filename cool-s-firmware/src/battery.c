/* Battery estimate from the supply voltage (rev1) */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/logging/log.h>
#include <hal/nrf_power.h>

#include "battery.h"

#ifdef CONFIG_BATTERY_LOG
#include <stdio.h>
#include <zephyr/fs/fs.h>
#include "media_files.h"
#endif

LOG_MODULE_REGISTER(battery);

#define BATTERY_INTERVAL K_SECONDS(30)
/* VDDH is measured through an internal divider */
#define VDDH_SCALE 5
/*
 * Spread out, so short load peaks only affect a few samples. The highest and
 * lowest quarter are discarded.
 */
#define SAMPLES 32
#define SAMPLE_INTERVAL_US 500
#define SAMPLES_TRIMMED (SAMPLES / 4)

static const struct adc_dt_spec vddh = ADC_DT_SPEC_GET_BY_IDX(DT_PATH(zephyr_user), 0);

/*
 * Battery voltage for each percent, from a discharge at 30 % brightness. See
 * CONFIG_BATTERY_LOG and tools/curve_from_log.py.
 */
static const uint16_t curve_mv[101] = {
	2790, 2990, 3104, 3188, 3252, 3304, 3345, 3378, 3398, 3411,  /* 0 % */
	3421, 3428, 3434, 3439, 3446, 3452, 3459, 3468, 3475, 3482,  /* 10 % */
	3492, 3498, 3505, 3512, 3518, 3522, 3529, 3534, 3540, 3545,  /* 20 % */
	3552, 3556, 3562, 3566, 3571, 3577, 3582, 3587, 3592, 3596,  /* 30 % */
	3601, 3606, 3612, 3618, 3624, 3628, 3638, 3643, 3650, 3656,  /* 40 % */
	3665, 3671, 3678, 3686, 3695, 3703, 3711, 3721, 3729, 3737,  /* 50 % */
	3746, 3756, 3763, 3771, 3778, 3788, 3794, 3803, 3812, 3822,  /* 60 % */
	3830, 3837, 3848, 3855, 3862, 3871, 3878, 3887, 3896, 3903,  /* 70 % */
	3911, 3918, 3926, 3933, 3942, 3950, 3957, 3964, 3969, 3976,  /* 80 % */
	3983, 3989, 3994, 4001, 4007, 4015, 4024, 4035, 4045, 4059,  /* 90 % */
	4075,                                                    /* 100 % */
};

static struct battery_state state;
static struct k_spinlock lock;
static bool calibrated;

static void measure(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(measure_work, measure);

static uint8_t percent_from_mv(uint16_t mv)
{
	uint8_t percent = 0;

	while (percent < 100 && mv >= curve_mv[percent + 1]) {
		percent++;
	}
	return percent;
}

static int read_mv(int32_t *mv)
{
	/* on the stack, as this can be called from two threads at once */
	int16_t raw[SAMPLES];
	struct adc_sequence_options options = {
		.interval_us = SAMPLE_INTERVAL_US,
		.extra_samplings = SAMPLES - 1,
	};
	struct adc_sequence sequence = {
		.buffer = raw,
		.buffer_size = sizeof(raw[0]),
		.calibrate = true,
	};
	int rc;

	adc_sequence_init_dt(&vddh, &sequence);
	/* calibration takes longer than the sample interval, so do it separately */
	if (!calibrated) {
		rc = adc_read_dt(&vddh, &sequence);
		if (rc) {
			return rc;
		}
		calibrated = true;
	}

	sequence.calibrate = false;
	sequence.options = &options;
	sequence.buffer_size = sizeof(raw);
	rc = adc_read_dt(&vddh, &sequence);
	/* -EBUSY only means that a sample was late */
	if (rc && rc != -EBUSY) {
		return rc;
	}

	/* insertion sort */
	for (int i = 1; i < SAMPLES; i++) {
		int16_t value = raw[i];
		int j = i;
		for (; j > 0 && raw[j - 1] > value; j--) {
			raw[j] = raw[j - 1];
		}
		raw[j] = value;
	}
	int32_t sum = 0;
	for (int i = SAMPLES_TRIMMED; i < SAMPLES - SAMPLES_TRIMMED; i++) {
		sum += raw[i];
	}
	*mv = sum / (SAMPLES - 2 * SAMPLES_TRIMMED);

	rc = adc_raw_to_millivolts_dt(&vddh, mv);
	*mv *= VDDH_SCALE;
	return rc;
}

#ifdef CONFIG_BATTERY_LOG
/* Logs "seconds since boot, mV, unloaded" for profiling the battery */
#define BATTERY_LOG_PATH MEDIA_ROOT "/battery.log"

static void log_reading(int32_t mv, bool unloaded)
{
	static bool started;
	struct fs_file_t file;
	char line[40];
	int len = 0;

	fs_file_t_init(&file);
	if (fs_open(&file, BATTERY_LOG_PATH, FS_O_CREATE | FS_O_APPEND | FS_O_WRITE) < 0) {
		return;
	}
	if (!started) {
		len = snprintf(line, sizeof(line), "# boot\n");
		started = true;
	}
	len += snprintf(&line[len], sizeof(line) - len, "%u,%d,%d\n",
			(uint32_t)(k_uptime_get() / 1000), mv, unloaded);
	fs_write(&file, line, len);
	fs_close(&file);
}
#endif

void battery_update(bool unloaded)
{
	bool usb = battery_usb_present();
	int32_t mv = 0;
	int rc = usb ? 0 : read_mv(&mv);

#ifdef CONFIG_BATTERY_LOG
	if (!usb && rc == 0) {
		log_reading(mv, unloaded);
	}
#endif

	k_spinlock_key_t key = k_spin_lock(&lock);
	if (usb) {
		/* the voltage reads too high while charging and shortly after */
		state.valid = false;
	} else if (rc == 0) {
		/* average out load peaks, but prefer readings without the LEDs */
		mv = state.valid && !unloaded ? (3 * state.mv + mv) / 4 : mv;
		state.mv = CLAMP(mv, 0, UINT16_MAX);
		state.percent = percent_from_mv(state.mv);
		state.valid = true;
	}
	state.usb = usb;
	struct battery_state now = state;
	k_spin_unlock(&lock, key);

	if (rc) {
		LOG_ERR("Could not read the battery voltage: %d", rc);
	} else if (usb) {
		LOG_DBG("On USB power");
	} else {
		LOG_DBG("Battery %u mV, %u%%%s", now.mv, now.percent, unloaded ? " without load" : "");
	}
}

static void measure(struct k_work *work)
{
	ARG_UNUSED(work);
	battery_update(false);
	k_work_schedule(&measure_work, BATTERY_INTERVAL);
}

bool battery_usb_present(void)
{
	return nrf_power_usbregstatus_vbusdet_get(NRF_POWER);
}

int battery_init(void)
{
	if (!adc_is_ready_dt(&vddh)) {
		LOG_ERR("ADC not ready");
		return -ENODEV;
	}
	int rc = adc_channel_setup_dt(&vddh);
	if (rc) {
		LOG_ERR("Could not set up the ADC channel: %d", rc);
		return rc;
	}
	k_work_schedule(&measure_work, K_NO_WAIT);
	return 0;
}

void battery_get(struct battery_state *out)
{
	k_spinlock_key_t key = k_spin_lock(&lock);
	*out = state;
	k_spin_unlock(&lock, key);
}
