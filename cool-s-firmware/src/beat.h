/*
 * Finds the beat of music in accelerometer samples. Once the tempo is known the
 * beats are predicted, before that every strong hit counts as one.
 */
#ifndef BEAT_H
#define BEAT_H

#include <stddef.h>
#include <stdint.h>

#include "param_range.h"

/* samples per second */
#define BEAT_RATE 1600
#define BEAT_NONE INT32_MAX

/*
 * Settings. The order is part of the settings file and SMP protocol, and has to
 * match web/js/settings.js.
 */
enum beat_param {
	BEAT_SET_SLOWEST,   /* tempo in bpm */
	BEAT_SET_FASTEST,   /* at least BEAT_BPM_GAP above it */
	BEAT_SET_CERTAINTY, /* needed to follow a tempo, 10 % steps */
	BEAT_SET_CARRY,     /* seconds the beats go on without the music's */
	BEAT_SET_MOVEMENT,  /* how much it is discounted, 10 % steps, 0 for not at all */
	BEAT_SET_TIMING,    /* 5 ms steps, later than BEAT_TIMING_ZERO or earlier */
	BEAT_SET_HIT,       /* weakest single hit in mg RMS, BEAT_HIT_OFF for none */
	BEAT_PARAMS,
};

#define BEAT_BPM_GAP 10
#define BEAT_TIMING_ZERO 10
#define BEAT_HIT_OFF 31

extern const struct param_range beat_param_ranges[BEAT_PARAMS];

/* Applies the settings at any time, values are not checked */
void beat_configure(const uint8_t values[BEAT_PARAMS]);

/* Starts over */
void beat_reset(void);

/* Takes the next samples, as read from the sensor at 2 g */
void beat_feed(const int16_t (*raw)[3], size_t count);

/* Samples until the next beat, 0 or less if it is due, BEAT_NONE if there is none */
int32_t beat_due(void);

/* Goes on to the beat after it. Returns the samples from beat to beat, 0 for a single hit. */
float beat_take(void);

#endif
