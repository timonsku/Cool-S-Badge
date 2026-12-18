#ifndef UPDATE_APPROVAL_H
#define UPDATE_APPROVAL_H

#include <stdbool.h>
#include <stdint.h>

#define UPDATE_APPROVAL_BUTTONS 4

bool update_approval_waiting(void);

/* Returns true if the prompt consumed the button change */
bool update_approval_button(unsigned int button, bool pressed);

/* Whether an upload is in progress, and how much arrived in thousandths */
bool update_approval_progress(uint32_t *permille);

#endif /* UPDATE_APPROVAL_H */
