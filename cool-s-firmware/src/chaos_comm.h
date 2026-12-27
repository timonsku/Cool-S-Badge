/*
 * Cool Chaos Communication, lets badges notice each other without a connection,
 * send each other messages and pass on scripts, see docs/CHAOS.md
 */
#ifndef CHAOS_COMM_H
#define CHAOS_COMM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/bluetooth/addr.h>
#include <zephyr/bluetooth/conn.h>

/* longest message in bytes */
#define CHAOS_DATA_MAX 200
/* most badges that can be nearby */
#define CHAOS_BADGES_MAX 128

/* Proximity goes from 0, barely in range, to 100, side by side */

/* The address is that of the badge's advertisement, or of a connected app */
struct chaos_message {
	bt_addr_le_t sender;
	uint8_t len;
	uint8_t data[CHAOS_DATA_MAX];
};

struct chaos_badge {
	bt_addr_le_t addr;
	uint8_t proximity;
};

/* Call once Bluetooth is on */
void chaos_comm_start(void);

/* Call after changing the setting */
void chaos_comm_update(void);

/* Stops scanning for a second, as it slows connections down */
void chaos_comm_pause(void);

/* Whether another badge is at the other end of a connection, not an app */
bool chaos_comm_owns(struct bt_conn *conn);

/* ---- for the running script, in its thread only ---- */

/* Whether the script wants to know the badges nearby and gets messages */
void chaos_comm_listen(bool nearby, bool messages);

/*
 * The number of badges nearby and the proximity of the closest one while
 * listening, script_wake() is called when either changes
 */
int chaos_comm_nearby(int *proximity);

/* Those badges in no order, returns how many fit */
size_t chaos_comm_badges(struct chaos_badge *out, size_t max);

/* Of one badge, 0 if it is not nearby */
int chaos_comm_proximity(const bt_addr_le_t *addr);

/*
 * Sends up to CHAOS_DATA_MAX bytes. False if it is switched off, too much is
 * waiting to be sent already or nobody nearby has this address.
 */
bool chaos_comm_send(const bt_addr_le_t *addr, const void *data, size_t len);

/* Takes the next message, script_wake() is called when there is one */
bool chaos_comm_receive(struct chaos_message *out);

/* Stops listening, and soon also sending */
void chaos_comm_script_ended(void);

#endif
