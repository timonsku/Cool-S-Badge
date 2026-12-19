#ifndef FIELD_BOOT_H
#define FIELD_BOOT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Call first. May restart the badge to install a new loader or to give up this one. */
void field_boot_init(void);
/* Restarts the badge if not called for 30 seconds */
void field_boot_alive(void);
/* True if a restart leads to a working application */
bool field_boot_can_leave(void);
/* Whether an upload that starts with this data is an application or loader for this layout */
bool field_boot_accepts(const uint8_t *data, size_t len);
/* Keeps this loader, until then MCUboot restores the previous firmware on a restart */
void field_boot_confirm(void);

#endif /* FIELD_BOOT_H */
