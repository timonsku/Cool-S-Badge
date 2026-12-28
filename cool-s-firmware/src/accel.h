/* The badge's accelerometer (rev2 only) */
#ifndef ACCEL_H
#define ACCEL_H

#include <stdbool.h>
#include <stdint.h>

#include "param_range.h"

/*
 * Acceleration in g, gravity included. As worn, x points right, y up and z out of
 * the front. Returns -ENODEV without an accelerometer.
 */
int accel_read(float g[3]);

/*
 * Events, passed to script_motion() with a detail, an accel_axis for taps and
 * an accel_side for ACCEL_ORIENTATION
 */
enum accel_event {
	ACCEL_TAP,
	ACCEL_DOUBLE_TAP,
	ACCEL_FREEFALL,
	/* movement, at most 5 a second */
	ACCEL_JOLT,
	/* no movement for a few seconds, and the first one after */
	ACCEL_STILL,
	ACCEL_MOVING,
	ACCEL_ORIENTATION,
};

enum accel_axis {
	ACCEL_AXIS_X,
	ACCEL_AXIS_Y,
	ACCEL_AXIS_Z,
};

enum accel_side {
	ACCEL_SIDE_TOP,     /* hanging upright */
	ACCEL_SIDE_BOTTOM,  /* upside down */
	ACCEL_SIDE_LEFT,
	ACCEL_SIDE_RIGHT,
	ACCEL_SIDE_FRONT,   /* lying face up */
	ACCEL_SIDE_BACK,    /* lying face down */
};

/* The side facing up and whether the badge moves. False without an accelerometer. */
bool accel_state(enum accel_side *side, bool *moving);

/*
 * Event settings as LIS2DW12 register values. The order is part of the settings
 * file and SMP protocol, and has to match web/js/settings.js.
 */
enum accel_param {
	ACCEL_SET_TAP_X,             /* tap threshold, 62.5 mg steps, 0 for off */
	ACCEL_SET_TAP_Y,
	ACCEL_SET_TAP_Z,
	ACCEL_SET_TAP_SHOCK,         /* longest tap, 8/ODR steps, 0 is 4/ODR */
	ACCEL_SET_TAP_QUIET,         /* quiet after a tap, 4/ODR steps, 0 is 2/ODR */
	ACCEL_SET_TAP_LATENCY,       /* most between double taps, 32/ODR steps, 0 is 16/ODR */
	ACCEL_SET_ORIENTATION,       /* 6D threshold, 80, 70, 60 or 50 degrees */
	ACCEL_SET_FREEFALL,          /* free-fall threshold, 156 to 500 mg in 8 steps */
	ACCEL_SET_FREEFALL_TIME,     /* 1/ODR steps */
	ACCEL_SET_JOLT,              /* wake-up threshold, 31.25 mg steps */
	ACCEL_SET_JOLT_TIME,         /* 1/ODR steps */
	ACCEL_SET_STILL_TIME,        /* sleep duration, 512/ODR steps, 0 is 16/ODR */
	ACCEL_PARAMS,
};

extern const struct param_range accel_param_ranges[ACCEL_PARAMS];

/* data rate in Hz, 0 without an accelerometer */
uint16_t accel_rate(void);

/* Applies the settings, values are not checked */
void accel_configure(const uint8_t values[ACCEL_PARAMS]);

enum accel_listen {
	ACCEL_LISTEN_OFF,
	ACCEL_LISTEN_SOUND, /* for accel_sound() */
	ACCEL_LISTEN_BEAT,  /* also calls script_beat() on the beat */
};

/*
 * Measures sound as vibration of the badge. Raises the sample rate, which
 * shortens the longest possible tap and quiet times.
 */
void accel_listen(enum accel_listen what);

/* RMS vibration above 30 Hz in mg since the last call */
int accel_sound(float *mg);

/*
 * Stops sampling and the interrupt before System OFF, which movement would
 * otherwise end. Only a reset turns it on again.
 */
void accel_power_off(void);

#endif
