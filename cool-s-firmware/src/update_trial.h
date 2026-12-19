#ifndef UPDATE_TRIAL_H
#define UPDATE_TRIAL_H

#include <stdbool.h>

void update_trial_poll(bool healthy);

void update_trial_failed(void);

#ifdef CONFIG_BOARD_COOL_S_NRF52840_LOADER
/* Tells rev1's firmware loader that this start was fine */
void update_trial_clear_starts(void);
#else
static inline void update_trial_clear_starts(void) {}
#endif

#endif /* UPDATE_TRIAL_H */
