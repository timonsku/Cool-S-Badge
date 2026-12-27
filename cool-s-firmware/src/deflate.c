/* See deflate.h */

#include <stdbool.h>
#include <string.h>

#include <zephyr/sys/util.h>

#include "deflate.h"

#define MATCH_MIN 3
#define MATCH_MAX 258
#define DISTANCE_MAX 32768
#define END_OF_BLOCK 256
#define FIRST_LENGTH 257
#define FIXED_CODES 1

/* places a sequence of 3 bytes was last seen at, for each hash the latest first */
#define HASH_BITS 9
#define HASH_DEPTH 2

static const uint16_t length_base[] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
				       31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t length_extra[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
				       2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t distance_base[] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,
					 33,  49,  65,  97,  129, 193,  257,  385,  513,  769,
					 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};

static int distance_extra(size_t code)
{
	return code < 4 ? 0 : code / 2 - 1;
}

/* ---- packing ---- */

struct writer {
	uint8_t *data;
	size_t len;
	uint32_t bits;
	int count;
};

/* lowest bit first */
static void put_bits(struct writer *w, uint32_t value, int count)
{
	w->bits |= value << w->count;
	w->count += count;
	while (w->count >= 8) {
		w->data[w->len++] = w->bits;
		w->bits >>= 8;
		w->count -= 8;
	}
}

/* highest bit first */
static void put_code(struct writer *w, uint32_t code, int count)
{
	uint32_t reversed = 0;

	for (int i = 0; i < count; i++) {
		reversed = reversed << 1 | (code >> i & 1);
	}
	put_bits(w, reversed, count);
}

static void put_symbol(struct writer *w, int symbol)
{
	if (symbol < 144) {
		put_code(w, 0x30 + symbol, 8);
	} else if (symbol < 256) {
		put_code(w, 0x190 + symbol - 144, 9);
	} else if (symbol < 280) {
		put_code(w, symbol - 256, 7);
	} else {
		put_code(w, 0xc0 + symbol - 280, 8);
	}
}

static void put_match(struct writer *w, size_t len, size_t distance)
{
	size_t code = ARRAY_SIZE(length_base) - 1;

	while (length_base[code] > len) {
		code--;
	}
	put_symbol(w, FIRST_LENGTH + code);
	put_bits(w, len - length_base[code], length_extra[code]);

	code = ARRAY_SIZE(distance_base) - 1;
	while (distance_base[code] > distance) {
		code--;
	}
	put_code(w, code, 5);
	put_bits(w, distance - distance_base[code], distance_extra(code));
}

/* positions + 1, 0 for none */
static uint16_t seen[BIT(HASH_BITS)][HASH_DEPTH];

static void remember(const uint8_t *buffer, size_t size, size_t at)
{
	if (size - at < MATCH_MIN) {
		return;
	}
	uint32_t value = buffer[at] | buffer[at + 1] << 8 | (uint32_t)buffer[at + 2] << 16;
	uint16_t *places = seen[value * 2654435761u >> (32 - HASH_BITS)];

	memmove(&places[1], places, (HASH_DEPTH - 1) * sizeof(places[0]));
	places[0] = at + 1;
}

/* The longest match for the data at a position, what is before from is overwritten */
static size_t find_match(const uint8_t *buffer, size_t size, size_t at, size_t from,
			 size_t *distance)
{
	size_t max = MIN(MATCH_MAX, size - at);
	size_t best = 0;

	if (max < MATCH_MIN) {
		return 0;
	}
	uint32_t value = buffer[at] | buffer[at + 1] << 8 | (uint32_t)buffer[at + 2] << 16;
	const uint16_t *places = seen[value * 2654435761u >> (32 - HASH_BITS)];

	for (int i = 0; i < HASH_DEPTH && places[i] > from; i++) {
		size_t place = places[i] - 1;
		size_t len = 0;

		if (at - place > DISTANCE_MAX) {
			break;
		}
		while (len < max && buffer[place + len] == buffer[at + len]) {
			len++;
		}
		if (len >= MATCH_MIN && len > best) {
			best = len;
			*distance = at - place;
		}
	}
	return best;
}

size_t deflate_pack(uint8_t *buffer, size_t size, size_t len)
{
	struct writer w = {.data = buffer};
	size_t start = size - len;
	size_t at = start;
	/* how far unpacking gets ahead of what it has read */
	size_t ahead = 0;

	memset(seen, 0, sizeof(seen));
	put_bits(&w, 1 | FIXED_CODES << 1, 3);
	while (at < size) {
		size_t distance = 0;
		size_t match = find_match(buffer, size, at, w.len, &distance);
		size_t next = at + MAX(match, 1);
		uint8_t literal = buffer[at];

		for (; at < next; at++) {
			remember(buffer, size, at);
		}
		/* a symbol takes up to 4 bytes */
		if (w.len + 4 > at) {
			return 0;
		}
		if (match) {
			put_match(&w, match, distance);
		} else {
			put_symbol(&w, literal);
		}
		size_t read = w.len + (w.count > 0);

		ahead = MAX(ahead, at - start > read ? at - start - read : 0);
	}
	put_symbol(&w, END_OF_BLOCK);
	put_bits(&w, 0, 7);
	return w.len < len && w.len + ahead <= size ? w.len : 0;
}

/* ---- unpacking ---- */

struct reader {
	const uint8_t *data;
	size_t at;
	size_t end;
	uint32_t bits;
	int count;
	bool failed;
};

static uint32_t get_bits(struct reader *r, int count)
{
	while (r->count < count) {
		if (r->at == r->end) {
			r->failed = true;
			return 0;
		}
		r->bits |= (uint32_t)r->data[r->at++] << r->count;
		r->count += 8;
	}
	uint32_t value = r->bits & BIT_MASK(count);

	r->bits >>= count;
	r->count -= count;
	return value;
}

static uint32_t get_code(struct reader *r, uint32_t code, int count)
{
	while (count--) {
		code = code << 1 | get_bits(r, 1);
	}
	return code;
}

/* the opposite of put_symbol() */
static size_t get_symbol(struct reader *r)
{
	uint32_t code = get_code(r, 0, 7);

	if (code < 0x18) {
		return 256 + code;
	}
	code = get_code(r, code, 1);
	if (code < 0xc0) {
		return code - 0x30;
	}
	if (code < 0xc8) {
		return 280 + code - 0xc0;
	}
	return 144 + get_code(r, code, 1) - 0x190;
}

size_t deflate_unpack(uint8_t *buffer, size_t size, size_t len)
{
	struct reader r = {.data = buffer, .at = size - len, .end = size};
	size_t out = 0;
	bool last;

	do {
		last = get_bits(&r, 1);
		if (get_bits(&r, 2) != FIXED_CODES) {
			return 0;
		}
		while (true) {
			size_t symbol = get_symbol(&r);

			if (r.failed) {
				return 0;
			}
			if (symbol == END_OF_BLOCK) {
				break;
			}
			if (symbol < END_OF_BLOCK) {
				/* would overwrite what is not read yet */
				if (out >= r.at) {
					return 0;
				}
				buffer[out++] = symbol;
				continue;
			}
			symbol -= FIRST_LENGTH;
			if (symbol >= ARRAY_SIZE(length_base)) {
				return 0;
			}
			size_t match = length_base[symbol] + get_bits(&r, length_extra[symbol]);
			size_t code = get_code(&r, 0, 5);

			if (code >= ARRAY_SIZE(distance_base)) {
				return 0;
			}
			size_t distance = distance_base[code] + get_bits(&r, distance_extra(code));

			if (r.failed || distance > out || match > r.at - MIN(out, r.at)) {
				return 0;
			}
			for (; match; match--, out++) {
				buffer[out] = buffer[out - distance];
			}
		}
	} while (!last);
	return out;
}
