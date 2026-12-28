/* See beat.h */

#include <math.h>
#include <stdbool.h>
#include <string.h>

#include <zephyr/sys/util.h>

#include "beat.h"

#define AXES 3
/* raw samples are filtered in steps of 1/128 */
#define FRACTION 128
/* mg^2 */
#define ENERGY (0.061f * 0.061f / (FRACTION * FRACTION))

/* Everything after the filters runs in steps of 10 ms */
#define STEP 16
#define STEPS_PER_S (BEAT_RATE / STEP)

/* 34 to 120 Hz, up to 230 Hz and above. The filter constants are in 1/256. */
#define BANDS 3
#define HIGH_PASS 32
static const uint8_t low_pass[BANDS - 1] = {96, 152};
/* twice the sensor's own noise in each band, in mg^2 */
static const float noise[BANDS] = {2.8f, 2.2f, 1.0f};
static const float band_weight[BANDS] = {0.35f, 0.5f, 0.5f};

/* Bumps of the badge are loud in the bands, but even louder at 8 to 22 Hz, where music is not */
#define SWING_HIGH_PASS 8
/* in 1/256 */
#define SWING_LOW_PASS 75
/* how much of it gets into each band */
static const float leak[BANDS] = {0.003f, 0.0001f, 0.0001f};
/* what is left of the bumps is no louder than that, compared to the usual level */
#define BURST 5
#define USUAL_STEPS 200

/* steps the level is averaged and its rise is measured over */
#define WINDOW 4
#define RISE 4
/* the music has stopped after that long */
#define QUIET_STEPS (3 * STEPS_PER_S)
/* the rise is highest this long after a hit, in samples */
#define ONSET_DELAY (BEAT_RATE * 40 / 1000)
#define ONSET_SCALE 32
#define CORRELATION_SCALE 4096

/* Tempos are told apart by the time 8 beats take, here at 200 and at 70 bpm in steps */
#define BEATS 8
#define SPAN(bpm) (BEATS * 60 * STEPS_PER_S / (bpm))
#define SPAN_MIN SPAN(200)
#define SPAN_MAX SPAN(70)
/* the longest a beat can take, at the slowest tempo set */
#define PERIOD_LIMIT(span_max) ((span_max) / BEATS + 1)
/* how much a repetition after that many beats counts */
static const struct {
	uint8_t beats;
	uint8_t weight;
} repeats[] = {{1, 2}, {2, 2}, {3, 2}, {4, 4}, {6, 1}, {8, 4}};
#define REPEAT_WEIGHTS 15
/* the score of a perfectly regular rhythm */
#define SCORE_ONE (1LL << 40)
/* tempos far from this one have to be clearer */
#define USUAL_BPM 130
/* a tempo close to the running one is preferred */
#define SAME_TEMPO 1.2f
/* steps remembered, a power of two */
#define HISTORY 1024
#define FOLD_BEATS 24

#define TEMPO_INTERVAL (STEPS_PER_S / 10)
#define LOCK_TIMES 3
/* to follow a tempo, and to keep following it */
#define SURE 0.13f
#define SURE_KEEP 0.06f
#define CLEAR 4
#define CLEAR_KEEP 3
/* of the last beats this many need an onset, as any few hits fit some tempo */
#define RECENT_BEATS 8
#define RECENT_ONSETS 4

/* Single hits are searched for in blocks of 2.5 ms */
#define BLOCK 4
#define BLOCK_UNIT 65536
#define HIT_BLOCKS 5
#define BEFORE_BLOCKS 12
#define HIT_INTERVAL (BEAT_RATE / 5)

const struct param_range beat_param_ranges[BEAT_PARAMS] = {
	[BEAT_SET_SLOWEST] = {70, 150, 70},
	[BEAT_SET_FASTEST] = {80, 200, 200},
	[BEAT_SET_CERTAINTY] = {1, 10, 3},
	[BEAT_SET_CARRY] = {0, 10, 0},
	[BEAT_SET_MOVEMENT] = {0, 10, 4},
	[BEAT_SET_TIMING] = {0, 20, BEAT_TIMING_ZERO},
	[BEAT_SET_HIT] = {4, BEAT_HIT_OFF, 4},
};

/* from the settings, one write each as they can change at any time */
static struct {
	int span_min;
	int span_max;
	/* in samples */
	int32_t later;
	/* in mg^2 */
	float hit;
	float certainty;
	float movement;
	uint32_t carry_steps;
} set;

static struct {
	uint32_t samples;
	/* filters */
	int32_t high[3][AXES];
	int32_t low[BANDS - 1][AXES];
	uint64_t energy[BANDS];
	int32_t swing[3][AXES];
	uint64_t swing_energy;

	/* onset strength of each step */
	uint32_t step;
	float swing_window[WINDOW];
	/* the strongest swing lately, in mg^2 */
	float swinging;
	float swung;
	float window[BANDS][WINDOW];
	float level[BANDS][RISE];
	/* mean of its logarithm */
	float usual[BANDS];
	float loudest[BANDS];
	float mean[BANDS];
	float rounding[BANDS];
	/* the last step louder than the sensor's noise */
	uint32_t heard;
	int8_t history[BANDS][HISTORY];
	/* how alike the history is to itself that many steps ago */
	int32_t correlation[BANDS][SPAN_MAX + 1];

	/* in steps, 0 if not known */
	float period;
	/* share of each band in the decisions */
	float share[BANDS];
	uint8_t agreed;
	bool locked;
	/* in samples */
	uint32_t next;
	uint32_t taken;
	/* the last beat, until it is known whether there was an onset */
	uint32_t check;
	bool checking;
	/* usual strength of the onset on a beat, and whether they still come, up to 1 */
	float strength;
	float support;
	/* the last step they did */
	uint32_t supported;

	uint64_t block;
	/* energies in steps of BLOCK_UNIT */
	uint32_t blocks[HIT_BLOCKS + BEFORE_BLOCKS];
	uint32_t block_count;
	float hit_peak;
	uint32_t hit_at;
	bool hit;
} s;

void beat_reset(void)
{
	memset(&s, 0, sizeof(s));
}

void beat_configure(const uint8_t values[BEAT_PARAMS])
{
	int slowest = values[BEAT_SET_SLOWEST];
	float hit = values[BEAT_SET_HIT];

	set.span_max = SPAN(slowest);
	set.span_min = SPAN(MAX(values[BEAT_SET_FASTEST], slowest + BEAT_BPM_GAP));
	set.later = (values[BEAT_SET_TIMING] - BEAT_TIMING_ZERO) * (BEAT_RATE / 200);
	set.hit = hit < BEAT_HIT_OFF ? hit * hit : INFINITY;
	/* 0.7 to 2 */
	set.certainty = (values[BEAT_SET_CERTAINTY] + 4) / 7.f;
	/* 0.25 to 16 */
	set.movement = values[BEAT_SET_MOVEMENT] ? exp2f((values[BEAT_SET_MOVEMENT] - 4) / 1.5f) : 0;
	set.carry_steps = values[BEAT_SET_CARRY] * STEPS_PER_S;
}

static bool supported(void)
{
	return s.support > 0.25f && s.step - s.heard < QUIET_STEPS;
}

static bool steady(void)
{
	return s.locked && (supported() || s.step - s.supported < set.carry_steps);
}

/* ---- single hits ---- */

static float block_mean(uint32_t from, uint32_t count)
{
	uint32_t sum = 0;

	for (uint32_t i = from; i < from + count; i++) {
		sum += s.blocks[(s.block_count - 1 - i) % ARRAY_SIZE(s.blocks)];
	}
	return sum * (BLOCK_UNIT * ENERGY / BLOCK) / count;
}

static void find_hit(void)
{
	/* cannot overflow when summed up */
	s.blocks[s.block_count++ % ARRAY_SIZE(s.blocks)] = MIN(s.block / BLOCK_UNIT, UINT32_MAX / 16);
	s.block = 0;
	if (s.block_count < BEAT_RATE / BLOCK / 4) {
		return;
	}

	float now = block_mean(0, HIT_BLOCKS);
	uint32_t since = s.samples - s.hit_at;

	s.hit_peak -= s.hit_peak * (BLOCK / (3.f * BEAT_RATE));
	if (since < BEAT_RATE / 16) {
		/* may still get stronger */
		s.hit_peak = MAX(s.hit_peak, now);
	}
	if (since > HIT_INTERVAL && now > set.hit + set.movement * s.swung && now > 0.5f * s.hit_peak &&
	    now > 2.5f * block_mean(HIT_BLOCKS, BEFORE_BLOCKS)) {
		s.hit_at = s.samples;
		s.hit_peak = MAX(s.hit_peak, now);
		s.hit = !steady() && s.samples - s.taken > HIT_INTERVAL;
	}
}

/* ---- movement ---- */

/* Runs once per block, on what the first high-pass removed */
static void filter_swing(void)
{
	for (int a = 0; a < AXES; a++) {
		int32_t v = s.high[0][a];

		if (s.samples == BLOCK) {
			s.swing[0][a] = v;
		}
		for (int i = 0; i < 2; i++) {
			s.swing[i][a] += (v - s.swing[i][a]) / SWING_HIGH_PASS;
			v -= s.swing[i][a];
		}
		s.swing[2][a] += (v - s.swing[2][a]) * SWING_LOW_PASS / 256;
		s.swing_energy += (int64_t)s.swing[2][a] * s.swing[2][a];
	}
}

static void find_swing(void)
{
	float level = 0;

	s.swing_window[s.step % WINDOW] = s.swing_energy * (ENERGY * BLOCK / STEP);
	s.swing_energy = 0;
	for (int i = 0; i < WINDOW; i++) {
		level += s.swing_window[i] / WINDOW;
	}
	/* a tenth is left after 0.2 s, and after 1 s for single hits */
	s.swinging = MAX(level, s.swinging * 0.9f);
	s.swung = MAX(level, s.swung * 0.98f);
}

/* ---- tempo ---- */

/* How suddenly the band got louder, compared to the average */
static int onset(int band)
{
	float level = 0;
	float bumps = set.movement * leak[band] * s.swinging;

	s.window[band][s.step % WINDOW] = s.energy[band] * (ENERGY / STEP);
	s.energy[band] = 0;
	for (int i = 0; i < WINDOW; i++) {
		level += s.window[band][i] / WINDOW;
	}
	level = MAX(level - bumps, 0);

	float loud = log2f(MAX(level, noise[band] / 4));

	s.usual[band] += (loud - s.usual[band]) / USUAL_STEPS;
	if (loud > s.usual[band] + log2f(BURST)) {
		level = BURST * exp2f(s.usual[band]);
	}
	if (level > 0.9f * noise[band]) {
		s.heard = s.step;
	}
	s.loudest[band] = MAX(s.loudest[band] * (1 - 1 / (4.f * STEPS_PER_S)), level);
	level = log2f(1 + level / (noise[band] + s.loudest[band] / 10 + bumps));

	float rise = MAX(level - s.level[band][s.step % RISE], 0);

	s.level[band][s.step % RISE] = level;
	if (s.step < WINDOW + RISE) {
		return 0;
	}
	s.mean[band] += (rise - s.mean[band]) / (1.5f * STEPS_PER_S);

	/* the rounding must not add up to an offset */
	float exact = (rise - s.mean[band]) * ONSET_SCALE + s.rounding[band];
	int rounded = lroundf(exact);

	s.rounding[band] = exact - rounded;
	return rounded;
}

static void correlate(int band, int now)
{
	const int8_t *history = s.history[band];
	int32_t *correlation = s.correlation[band];

	/* forgets within 5 s */
	for (uint32_t i = 0; i <= SPAN_MAX; i++) {
		int32_t product = now * history[(s.step - i) % HISTORY] * CORRELATION_SCALE;

		correlation[i] += (product - correlation[i]) / 512;
	}
}

/* How well the time of 8 beats explains the band, up to most_regular() */
static int32_t regularity(int band, int span)
{
	const int32_t *correlation = s.correlation[band];
	int32_t sum = 0;

	for (size_t i = 0; i < ARRAY_SIZE(repeats); i++) {
		sum += repeats[i].weight *
		       correlation[(span * repeats[i].beats + BEATS / 2) / BEATS];
	}
	return sum;
}

static float most_regular(int band)
{
	/* keeps the gain in find_period() below 2^31 */
	return MAX((float)REPEAT_WEIGHTS * s.correlation[band][0], 1024);
}

/* Up to SCORE_ONE */
static int64_t score(int span, const int32_t gain[BANDS])
{
	int64_t sum = 0;

	for (int b = 0; b < BANDS; b++) {
		sum += (int64_t)regularity(b, span) * gain[b];
	}
	return sum;
}

static float preference(int span)
{
	float ratio = span / (float)SPAN(USUAL_BPM);
	float distance = ratio - 1 / ratio;
	bool same = fabsf(span - s.period * BEATS) < s.period * BEATS * 0.03f;

	return (same ? SAME_TEMPO : 1) / (1 + 0.4f * distance * distance);
}

/* Where the top of the curve through three points is, -0.5 to 0.5 from the middle one */
static float top(float before, float middle, float after)
{
	float curve = before - 2 * middle + after;
	float at = curve < 0 ? 0.5f * (before - after) / curve : 0;

	return CLAMP(at, -0.5f, 0.5f);
}

/* Returns how sure the tempo is */
static float find_period(void)
{
	int32_t gain[BANDS];
	int32_t regular[BANDS] = {0};
	float best = 0;
	int64_t best_score = 0, least = 0;
	int best_span = 0;
	int span_min = set.span_min, span_max = set.span_max;

	for (int b = 0; b < BANDS; b++) {
		gain[b] = s.share[b] * SCORE_ONE / most_regular(b);
	}
	for (int span = span_min; span <= span_max; span++) {
		int64_t sum = 0;

		for (int b = 0; b < BANDS; b++) {
			int32_t r = regularity(b, span);

			regular[b] = MAX(regular[b], r);
			sum += (int64_t)r * gain[b];
		}
		if (sum <= least) {
			continue;
		}

		float rated = sum * preference(span);

		if (rated > best) {
			best = rated;
			best_score = sum;
			best_span = span;
			least = best / SAME_TEMPO;
		}
	}

	if (best_span) {
		s.period = (best_span + top(score(best_span - 1, gain), best_score,
					    score(best_span + 1, gain))) / BEATS;
	}

	/* the regular bands decide, movement and noise are not */
	float sum = 0;

	for (int b = 0; b < BANDS; b++) {
		float r = regular[b] / most_regular(b) + 0.02f;

		s.share[b] = band_weight[b] * r * sqrtf(r);
		sum += s.share[b];
	}
	for (int b = 0; b < BANDS; b++) {
		s.share[b] /= sum;
	}
	return best_score / (float)SCORE_ONE;
}

/* The bands' onsets together */
static float onset_at(uint32_t step)
{
	float sum = 0;

	for (int b = 0; b < BANDS; b++) {
		sum += s.share[b] * s.history[b][step % HISTORY];
	}
	return sum;
}

/*
 * Finds the steps since the last onset on a beat, from the onsets of the last
 * beats on top of each other. Sets a bit for each of RECENT_BEATS that had one,
 * the latest in bit 0. Returns how much it stands out, in standard deviations.
 */
static float find_phase(bool same, float *phase, uint32_t *onsets)
{
	static float fold[PERIOD_LIMIT(SPAN_MAX) + 1];
	static int32_t sums[PERIOD_LIMIT(SPAN_MAX) + 1];
	int steps = lroundf(s.period);
	int beats = MIN((HISTORY - 1) / s.period, FOLD_BEATS);
	uint32_t start[FOLD_BEATS];
	int weight[FOLD_BEATS];
	float shares = 0, weights = 0, squares = 0;

	for (int beat = 0; beat < beats; beat++) {
		start[beat] = s.step - lroundf(beat * s.period);
		weight[beat] = beat ? weight[beat - 1] * 9 / 10 : 256;
		weights += weight[beat];
		squares += weight[beat] * weight[beat];
	}
	memset(fold, 0, sizeof(fold));
	for (int b = 0; b < BANDS; b++) {
		if (s.correlation[b][0] <= 0) {
			continue;
		}
		memset(sums, 0, sizeof(sums));
		for (int beat = 0; beat < beats; beat++) {
			for (int i = 0; i < steps; i++) {
				sums[i] += weight[beat] * s.history[b][(start[beat] - i) % HISTORY];
			}
		}

		float gain = s.share[b] / sqrtf(s.correlation[b][0] / (float)CORRELATION_SCALE);

		for (int i = 0; i < steps; i++) {
			fold[i] += gain * sums[i];
		}
		shares += s.share[b] * s.share[b];
	}
	if (shares == 0) {
		return 0;
	}

	/* where the running beat has its onset */
	float expected = fmodf(-((int32_t)(s.next - s.samples) + ONSET_DELAY) / (float)STEP, s.period);
	float best = 0;
	int at = 0;

	if (expected < 0) {
		expected += s.period;
	}
	for (int i = 0; i < steps; i++) {
		float sum = fold[i] + (fold[(i + 1) % steps] + fold[(i + steps - 1) % steps]) / 2;
		float distance = fabsf(i - expected);

		if (same && MIN(distance, s.period - distance) < s.period / 10) {
			sum *= 1.15f;
		}
		if (sum > best) {
			best = sum;
			at = i;
		}
	}
	*phase = at + top(fold[(at + steps - 1) % steps], fold[at], fold[(at + 1) % steps]);

	float usual = 0;

	for (int beat = 0; beat < beats; beat++) {
		usual += weight[beat] * onset_at(start[beat] - at) / weights;
	}
	*onsets = 0;
	for (int beat = 0; beat < RECENT_BEATS; beat++) {
		*onsets |= (onset_at(start[beat] - at) > usual / 2) << beat;
	}
	/* falls slowly, else noise would pass for a beat after the music stopped */
	s.strength = same ? MAX(usual, s.strength * 0.99f) : usual;
	return fold[at] / sqrtf(shares * squares);
}

/* Only every second beat had an onset, so the music is half as fast */
static bool every_second(uint32_t onsets)
{
	uint32_t even = onsets & 0x55555555, odd = onsets & 0xaaaaaaaa;

	return (even == 0 || odd == 0) && POPCOUNT(onsets) >= RECENT_BEATS / 2 - 1;
}

static void find_tempo(void)
{
	float before = s.period;
	float phase = 0;
	uint32_t onsets = 0;
	bool carried = steady() && !supported();
	float sure = find_period();

	if (s.period == 0) {
		return;
	}

	bool same = fabsf(s.period - before) < before * 0.04f;
	float clear = find_phase(same, &phase, &onsets);

	if (s.period * 2 < PERIOD_LIMIT(set.span_max) && every_second(onsets)) {
		s.period *= 2;
		same = fabsf(s.period - before) < before * 0.04f;
		clear = find_phase(same, &phase, &onsets);
	}

	/* never less certain than to keep following it */
	bool found = sure > MAX(SURE * set.certainty, SURE_KEEP) &&
		     clear > MAX(CLEAR * set.certainty, CLEAR_KEEP) &&
		     POPCOUNT(onsets) >= RECENT_ONSETS;

	if (carried && !(found && same)) {
		/* the rest of the music has no say in it */
		s.period = before;
		return;
	}

	float period = s.period * STEP;
	float wait = period - fmodf(phase * STEP + ONSET_DELAY, period);
	float since = (int32_t)(s.samples - s.taken);

	if (since + wait < period / 2) {
		/* just had this one */
		wait += period;
	} else if (steady() && since < 1.5f * period && since + wait > 1.5f * period) {
		/* did not have the one before yet */
		wait -= period;
	}
	s.next = s.samples + lroundf(wait);

	if (s.locked) {
		s.locked = sure > SURE_KEEP && clear > CLEAR_KEEP;
		s.agreed = 0;
	} else {
		s.agreed = found ? (same ? s.agreed + 1 : 1) : 0;
		if (s.agreed >= LOCK_TIMES) {
			s.locked = true;
			s.hit = false;
			s.support = POPCOUNT(onsets) / (float)RECENT_BEATS;
		}
	}
}

/* The next beat becomes the last one */
static void pass_beat(void)
{
	s.check = s.next;
	s.checking = true;
	s.next += lroundf(s.period * STEP);
}

static void check_beat(void)
{
	float strongest = 0;

	if (!s.checking || (int32_t)(s.samples - s.check) < ONSET_DELAY + 2 * STEP) {
		return;
	}
	for (int i = 0; i < 5; i++) {
		strongest = fmaxf(strongest, onset_at(s.step - i));
	}
	if (s.strength > 0) {
		s.support += (MIN(strongest / s.strength, 1) - s.support) * 0.3f;
	}
	s.checking = false;
}

static void next_step(void)
{
	find_swing();
	for (int b = 0; b < BANDS; b++) {
		int now = onset(b);

		now = CLAMP(now, INT8_MIN, INT8_MAX);
		s.history[b][s.step % HISTORY] = now;
		correlate(b, now);
	}
	check_beat();
	if (s.locked && supported()) {
		s.supported = s.step;
	}
	if (!steady() && s.period > 0 && (int32_t)(s.samples - s.next) >= 0) {
		pass_beat();
	}
	if (s.step % TEMPO_INTERVAL == 0 && s.step > STEPS_PER_S * 3 / 2) {
		find_tempo();
	}
	s.step++;
}

/* ---- samples ---- */

static void filter(const int16_t raw[AXES])
{
	for (int a = 0; a < AXES; a++) {
		int32_t v = raw[a] * FRACTION;

		if (s.samples == 0) {
			/* starts at gravity */
			s.high[0][a] = v;
		}
		for (size_t i = 0; i < ARRAY_SIZE(s.high); i++) {
			s.high[i][a] += (v - s.high[i][a]) * HIGH_PASS / 256;
			v -= s.high[i][a];
		}
		s.block += (int64_t)v * v;
		for (int b = 0; b < BANDS - 1; b++) {
			s.low[b][a] += (int64_t)(v - s.low[b][a]) * low_pass[b] / 256;
			s.energy[b] += (int64_t)s.low[b][a] * s.low[b][a];
			v -= s.low[b][a];
		}
		s.energy[BANDS - 1] += (int64_t)v * v;
	}
}

void beat_feed(const int16_t (*raw)[AXES], size_t count)
{
	for (size_t i = 0; i < count; i++) {
		filter(raw[i]);
		s.samples++;
		if (s.samples % BLOCK == 0) {
			filter_swing();
			find_hit();
		}
		if (s.samples % STEP == 0) {
			next_step();
		}
	}
}

int32_t beat_due(void)
{
	if (steady()) {
		return s.next + set.later - s.samples;
	}
	return s.hit ? 0 : BEAT_NONE;
}

float beat_take(void)
{
	s.hit = false;
	if (!steady()) {
		s.taken = s.samples;
		return 0;
	}
	s.taken = s.next;
	pass_beat();
	return s.period * STEP;
}
