/*
 * Connections between badges, for messages and scripts in both directions. One
 * to another badge and one from another badge at a time. On the system work
 * queue only.
 */
#ifndef CHAOS_LINK_H
#define CHAOS_LINK_H

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/uuid.h>

#define CHAOS_UUID(n) BT_UUID_128_ENCODE(0xc001c4a0 + (n), 0x5a3a, 0x4a2a, 0x9e0a, 0x9faa62ad81df)
#define CHAOS_UUID_SERVICE CHAOS_UUID(0)
#define CHAOS_UUID_MESSAGE CHAOS_UUID(1)
#define CHAOS_UUID_SCRIPT CHAOS_UUID(2)

/* ATT errors that answer a write, besides BT_ATT_ERR_WRITE_REQ_REJECTED */
enum chaos_answer {
	CHAOS_OK = 0,
	CHAOS_NOT_WANTED = 0x80,
	CHAOS_BUSY = 0x81,
	CHAOS_DAMAGED = 0x82,
};

/* addr is always that of a badge's advertisement */

/* Scanning has to be off, and no other connection to a badge open */
int chaos_link_connect(const bt_addr_le_t *addr);

/* Takes a connection from another badge */
void chaos_link_accept(struct bt_conn *conn);

/* Whether there is or will be a connection to another badge */
bool chaos_link_outgoing(void);

bool chaos_link_connecting(void);

/* Whether another badge is connected to this one */
bool chaos_link_visited(void);

/* Whether a badge is connected in either direction */
bool chaos_link_connected(const bt_addr_le_t *addr);

/* Whether a script is being sent */
bool chaos_link_sharing(void);

/* The other side has sent something */
void chaos_link_used(struct bt_conn *conn);

/*
 * Sends what is waiting and closes connections that are not used any more,
 * sooner if they are in the way of others. Lowers next, an uptime in ms, to when
 * to call this again.
 */
void chaos_link_run(bool in_the_way, int64_t *next);

void chaos_link_close(void);

/* ---- implemented in chaos_comm.c ---- */

/* Copies the next message for a badge, returns its length or -1 */
int chaos_comm_next_message(const bt_addr_le_t *addr, uint8_t *data);

/* It has arrived, or never will */
void chaos_comm_message_done(const bt_addr_le_t *addr);

/* Whether a badge gets the script being sent. fast: on LE 2M instead of LE Coded */
bool chaos_comm_wants_script(const bt_addr_le_t *addr, bool *fast);

/* The badge has the script or does not want it */
void chaos_comm_script_done(const bt_addr_le_t *addr);

/* connected: false if it could not be reached */
void chaos_comm_link_ended(const bt_addr_le_t *addr, bool connected);

#endif
