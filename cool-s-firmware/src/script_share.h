/*
 * The script being sent to nearby badges or received from one, see
 * docs/CHAOS.md. chaos_link.c has the connections.
 */
#ifndef SCRIPT_SHARE_H
#define SCRIPT_SHARE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "badge_settings.h"
#include "chaos_link.h"

/* a hash, two sizes and the name */
#define SHARE_OFFER_MAX (SCRIPT_HASH_LEN + 4 + SCRIPT_NAME_MAX)

struct shared_script {
	uint8_t hash[SCRIPT_HASH_LEN];
	char name[SCRIPT_NAME_MAX + 1];
	size_t size;
};

/* ---- for the running script, in its thread only ---- */

/*
 * Starts sending the running script. Returns -EACCES if switched off, -EBUSY
 * while one is sent, -EFBIG, or -ESTALE if its file has changed.
 */
int script_share_start(void);

/* ---- for the connections, on the system work queue only ---- */

bool script_share_sending(void);

/* Returns the length, out has room for SHARE_OFFER_MAX bytes */
size_t script_share_offer(uint8_t *out);

/* What to send after the offer, NULL when sending was stopped */
const uint8_t *script_share_data(size_t *len);

/* No badge is left to send it to */
void script_share_sent(void);

/* Takes a write, the offer comes first. conn only tells connections apart. */
enum chaos_answer script_share_receive(const void *conn, const uint8_t *data, size_t len);

void script_share_disconnected(const void *conn);

bool script_share_receiving(void);

/* ---- for the rest of the firmware ---- */

/* Stops sending or receiving, false if a received script is about to start */
bool script_share_stop(void);

/* The script that has arrived, NULL if there is none. Call script_share_done() after it. */
const uint8_t *script_share_received(struct shared_script *out);

/* broken: do not take this script again until the badge restarts */
void script_share_done(bool broken);

/* Puts the script on the blacklist the second time */
void script_share_rejected(const struct shared_script *script);

/* Implemented in main.c, script_share_received() has a script */
void display_script_received(void);

#endif
