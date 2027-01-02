/* A battery that is always charged */
#include "battery.h"

#include <zephyr/sys/util.h>

int battery_init(void)
{
	return 0;
}

void battery_update(bool unloaded)
{
	ARG_UNUSED(unloaded);
}

void battery_get(struct battery_state *out)
{
	*out = (struct battery_state){.valid = true, .mv = 4100, .percent = 100};
}

bool battery_usb_present(void)
{
	return false;
}
