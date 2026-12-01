#ifndef UPDATE_APPROVAL_H
#define UPDATE_APPROVAL_H

#include <stdbool.h>
#include <stdint.h>

#define UPDATE_APPROVAL_BUTTONS 4

/* True while the badge waits for the button presses. */
bool update_approval_waiting(void);

/* Feed every button change. Returns true if the prompt consumed it. */
bool update_approval_button(unsigned int button, bool pressed);

/*
 * While an approved upload is coming in, true with how much of it arrived, in
 * thousandths. Turns false once it is complete or no chunk came for a while.
 */
bool update_approval_progress(uint32_t *permille);

#endif /* UPDATE_APPROVAL_H */
