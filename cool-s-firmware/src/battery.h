/*
 * Battery state of charge, from the voltage on rev1 (battery.c) and from the
 * nPM1300 on rev2 (battery_npm1300.c)
 */
#ifndef BATTERY_H
#define BATTERY_H

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/sys/util_macro.h>

struct battery_state {
	bool usb;        /* on USB power */
	/* mv and percent are valid, never the case on rev1 while on USB */
	bool valid;
	bool charging;   /* the charger is charging the battery (rev2 only) */
	uint16_t mv;     /* averaged battery voltage */
	uint8_t percent; /* 0..100 */
};

/* Starts periodic measurements */
int battery_init(void);

/* Measures now, takes about 10 ms. Set unloaded if the LEDs are off. */
void battery_update(bool unloaded);

/* The latest measurement */
void battery_get(struct battery_state *out);

/* Whether USB power is present, also before battery_init() (rev2 only) */
bool battery_usb_present(void);

/* Whether the LEDs should be off for a reading */
static inline bool battery_wants_unloaded(void)
{
	return !IS_ENABLED(CONFIG_BADGE_FUEL_GAUGE);
}

#endif
