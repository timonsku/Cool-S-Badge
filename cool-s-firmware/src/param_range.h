/* The values a setting can have, kept as one byte each */
#ifndef PARAM_RANGE_H
#define PARAM_RANGE_H

#include <stdint.h>

struct param_range {
	uint8_t min;
	uint8_t max;
	uint8_t def;
};

#endif
