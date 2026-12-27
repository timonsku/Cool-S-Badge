/* See chaos_link.h */

#include <errno.h>
#include <string.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/logging/log.h>

#include "chaos_comm.h"
#include "chaos_link.h"
#include "script_share.h"

LOG_MODULE_REGISTER(chaos_link, LOG_LEVEL_INF);

#define CONNECT_MS 5000
#define LOST_MS 5000
/* the side that connected closes an unused connection, the other one only if that fails */
#define UNUSED_MS 3000
#define VISITOR_UNUSED_MS 15000
#define ANSWER_MS 15000
#define BUSY_RETRY_MS 100
/* type and handle of a write */
#define WRITE_HEADER 3

struct link {
	struct bt_conn *conn; /* NULL if unused */
	bt_addr_le_t addr;
	enum {
		CONNECTING,
		READY,
		EXCHANGING,
		DISCOVERING,
		MESSAGE,
		OFFER,
		SCRIPT,
	} state;
	bool exchanged; /* the MTU */
	bool discovered;
	bool closing;
	/* 0 if the other side does not have them */
	uint16_t message_handle;
	uint16_t script_handle;
	size_t sent; /* of the script */
	/* uptimes in ms */
	int64_t used_at;
	int64_t wait_until;
	union {
		struct bt_gatt_exchange_params exchange;
		struct bt_gatt_discover_params discover;
		struct bt_gatt_write_params write;
	} request;
};
static struct link outgoing;
static struct link visitor;

static struct link *find_link(const struct bt_conn *conn)
{
	return !conn                  ? NULL :
	       conn == outgoing.conn ? &outgoing :
	       conn == visitor.conn  ? &visitor : NULL;
}

static bool is_open(const struct link *link)
{
	struct bt_conn_info info;

	return link && link->conn && link->state != CONNECTING && !link->closing &&
	       bt_conn_get_info(link->conn, &info) == 0 && info.state == BT_CONN_STATE_CONNECTED;
}

static void close(struct link *link)
{
	if (link->conn && !link->closing) {
		link->closing = true;
		bt_conn_disconnect(link->conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
	}
}

static bool send_next(struct link *link);

/* The link that got an answer, NULL if the connection is gone */
static struct link *answered(struct bt_conn *conn)
{
	struct link *link = find_link(conn);

	if (!is_open(link)) {
		return NULL;
	}
	link->used_at = k_uptime_get();
	return link;
}

/* After an answer */
static void proceed(struct link *link)
{
	link->state = READY;
	if (!send_next(link)) {
		chaos_comm_update();
	}
}

static void exchanged(struct bt_conn *conn, uint8_t err, struct bt_gatt_exchange_params *params)
{
	struct link *link = answered(conn);

	ARG_UNUSED(err);
	ARG_UNUSED(params);
	if (link) {
		link->exchanged = true;
		proceed(link);
	}
}

static int discover(struct link *link, uint8_t type, uint16_t start, uint16_t end);

static uint8_t discovered(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			  struct bt_gatt_discover_params *params)
{
	static const struct bt_uuid_128 message = BT_UUID_INIT_128(CHAOS_UUID_MESSAGE);
	static const struct bt_uuid_128 script = BT_UUID_INIT_128(CHAOS_UUID_SCRIPT);
	struct link *link = answered(conn);

	if (!link) {
		return BT_GATT_ITER_STOP;
	}
	if (attr && params->type == BT_GATT_DISCOVER_PRIMARY) {
		const struct bt_gatt_service_val *service = attr->user_data;

		if (discover(link, BT_GATT_DISCOVER_CHARACTERISTIC, attr->handle,
			     service->end_handle)) {
			close(link);
		}
		return BT_GATT_ITER_STOP;
	}
	if (attr) {
		const struct bt_gatt_chrc *chrc = attr->user_data;

		if (bt_uuid_cmp(chrc->uuid, &message.uuid) == 0) {
			link->message_handle = chrc->value_handle;
		} else if (bt_uuid_cmp(chrc->uuid, &script.uuid) == 0) {
			link->script_handle = chrc->value_handle;
		}
		if (!link->message_handle || !link->script_handle) {
			return BT_GATT_ITER_CONTINUE;
		}
	}
	link->discovered = true;
	proceed(link);
	return BT_GATT_ITER_STOP;
}

static void written(struct bt_conn *conn, uint8_t err, struct bt_gatt_write_params *params);

/* Copies the data */
static int write(struct link *link, uint16_t handle, const void *data, size_t len)
{
	link->request.write = (struct bt_gatt_write_params){
		.func = written,
		.handle = handle,
		.data = data,
		.length = len,
	};
	return bt_gatt_write(link->conn, &link->request.write);
}

static int write_script(struct link *link)
{
	size_t len;
	const uint8_t *data = script_share_data(&len);

	link->state = SCRIPT;
	return data ? write(link, link->script_handle, &data[link->sent],
			    MIN(len - link->sent, bt_gatt_get_mtu(link->conn) - WRITE_HEADER))
		    : -ECANCELED;
}

static void script_written(struct link *link, uint8_t err, size_t len)
{
	size_t all;

	if (err == CHAOS_NOT_WANTED) {
		chaos_comm_script_done(&link->addr);
		proceed(link);
		return;
	}
	if (err) {
		LOG_INF("Script not taken, answer 0x%02x", err);
		close(link);
		return;
	}
	link->sent += link->state == SCRIPT ? len : 0;
	if (script_share_data(&all) && link->sent == all) {
		LOG_INF("Script sent");
		chaos_comm_script_done(&link->addr);
		proceed(link);
	} else if (write_script(link)) {
		close(link);
	}
}

static void written(struct bt_conn *conn, uint8_t err, struct bt_gatt_write_params *params)
{
	struct link *link = answered(conn);

	if (!link) {
		return;
	}
	if (link->state != MESSAGE) {
		script_written(link, err, params->length);
		return;
	}
	if (err == CHAOS_BUSY) {
		link->wait_until = link->used_at + BUSY_RETRY_MS;
	} else {
		if (err) {
			LOG_INF("Message not taken, answer 0x%02x", err);
		}
		chaos_comm_message_done(&link->addr);
	}
	proceed(link);
}

static int exchange(struct link *link)
{
	link->state = EXCHANGING;
	link->request.exchange = (struct bt_gatt_exchange_params){.func = exchanged};
	return bt_gatt_exchange_mtu(link->conn, &link->request.exchange);
}

/* The service first and then its characteristics, as looking through all takes much longer */
static int discover(struct link *link, uint8_t type, uint16_t start, uint16_t end)
{
	static const struct bt_uuid_128 service = BT_UUID_INIT_128(CHAOS_UUID_SERVICE);

	link->state = DISCOVERING;
	link->request.discover = (struct bt_gatt_discover_params){
		.uuid = type == BT_GATT_DISCOVER_PRIMARY ? &service.uuid : NULL,
		.func = discovered,
		.start_handle = start,
		.end_handle = end,
		.type = type,
	};
	return bt_gatt_discover(link->conn, &link->request.discover);
}

/* -ENOENT if nothing is waiting */
static int start(struct link *link)
{
	uint8_t data[MAX(CHAOS_DATA_MAX, SHARE_OFFER_MAX)];
	int len = chaos_comm_next_message(&link->addr, data);
	bool fast;

	if (len < 0 && !chaos_comm_wants_script(&link->addr, &fast)) {
		return -ENOENT;
	}
	if (!link->exchanged && bt_gatt_get_mtu(link->conn) < CHAOS_DATA_MAX + WRITE_HEADER) {
		return exchange(link);
	}
	if (!link->discovered) {
		return discover(link, BT_GATT_DISCOVER_PRIMARY, BT_ATT_FIRST_ATTRIBUTE_HANDLE,
				BT_ATT_LAST_ATTRIBUTE_HANDLE);
	}
	if (len >= 0) {
		if (!link->message_handle || len > bt_gatt_get_mtu(link->conn) - WRITE_HEADER) {
			chaos_comm_message_done(&link->addr);
			return -ENOTSUP;
		}
		link->state = MESSAGE;
		return write(link, link->message_handle, data, len);
	}
	if (!link->script_handle) {
		chaos_comm_script_done(&link->addr);
		return -ENOTSUP;
	}
	if (fast) {
		bt_conn_le_phy_update(link->conn, BT_CONN_LE_PHY_PARAM_2M);
	}
	link->state = OFFER;
	link->sent = 0;
	return write(link, link->script_handle, data, script_share_offer(data));
}

/* Sends the next thing that is waiting, false if there is none for now */
static bool send_next(struct link *link)
{
	if (!is_open(link) || link->state != READY || k_uptime_get() < link->wait_until) {
		return false;
	}
	/* connected to each other, one is enough */
	if (link == &visitor && is_open(&outgoing) &&
	    bt_addr_le_eq(&visitor.addr, &outgoing.addr)) {
		return false;
	}
	int rc = start(link);

	if (rc == 0) {
		link->used_at = k_uptime_get();
		return true;
	}
	link->state = READY;
	if (rc != -ENOENT) {
		link->wait_until = k_uptime_get() + BUSY_RETRY_MS;
	}
	return false;
}

static void run(struct link *link, bool in_the_way, int64_t *next)
{
	int64_t now = k_uptime_get();
	int64_t close_at;

	if (!is_open(link)) {
		return;
	}
	send_next(link);
	close_at = link->used_at + (link->state != READY ? ANSWER_MS :
				    link == &visitor     ? VISITOR_UNUSED_MS :
				    in_the_way           ? 0 : UNUSED_MS);
	if (now >= close_at) {
		close(link);
		/* no need to hurry any more */
		close_at = now + ANSWER_MS;
	}
	*next = MIN(*next, close_at);
	if (now < link->wait_until) {
		*next = MIN(*next, link->wait_until);
	}
}

void chaos_link_run(bool in_the_way, int64_t *next)
{
	/* it came to us first */
	if (chaos_link_connecting() && is_open(&visitor) &&
	    bt_addr_le_eq(&visitor.addr, &outgoing.addr)) {
		close(&outgoing);
	}
	run(&outgoing, in_the_way, next);
	run(&visitor, false, next);
}

int chaos_link_connect(const bt_addr_le_t *addr)
{
	static const struct bt_conn_le_create_param create = {
		.options = BT_CONN_LE_OPT_CODED | BT_CONN_LE_OPT_NO_1M,
		.interval = BT_GAP_MS_TO_SCAN_INTERVAL(100),
		.window = BT_GAP_MS_TO_SCAN_WINDOW(100),
		.timeout = CONNECT_MS / 10,
	};
	/* 15 ms */
	static const struct bt_le_conn_param param =
		BT_LE_CONN_PARAM_INIT(12, 12, 0, LOST_MS / 10);

	outgoing = (struct link){.addr = *addr};
	return bt_conn_le_create(addr, &create, &param, &outgoing.conn);
}

void chaos_link_accept(struct bt_conn *conn)
{
	visitor = (struct link){
		.conn = bt_conn_ref(conn),
		.addr = *bt_conn_get_dst(conn),
		.state = READY,
		.used_at = k_uptime_get(),
	};
	/* see chaos_comm_start() */
	visitor.addr.a.val[5] ^= 1;
}

bool chaos_link_outgoing(void)
{
	return outgoing.conn;
}

bool chaos_link_connecting(void)
{
	return outgoing.conn && outgoing.state == CONNECTING;
}

bool chaos_link_visited(void)
{
	return visitor.conn;
}

bool chaos_link_connected(const bt_addr_le_t *addr)
{
	return (is_open(&outgoing) && bt_addr_le_eq(&outgoing.addr, addr)) ||
	       (is_open(&visitor) && bt_addr_le_eq(&visitor.addr, addr));
}

bool chaos_link_sharing(void)
{
	return (outgoing.conn && outgoing.state >= OFFER) ||
	       (visitor.conn && visitor.state >= OFFER);
}

void chaos_link_used(struct bt_conn *conn)
{
	struct link *link = find_link(conn);

	if (link) {
		link->used_at = k_uptime_get();
	}
}

void chaos_link_close(void)
{
	close(&outgoing);
	close(&visitor);
}

static void ended(struct link *link)
{
	bt_conn_unref(link->conn);
	link->conn = NULL;
	if (link == &outgoing) {
		chaos_comm_link_ended(&link->addr, link->state != CONNECTING);
	}
	chaos_comm_update();
}

static void on_connected(struct bt_conn *conn, uint8_t err)
{
	if (!conn || conn != outgoing.conn) {
		return;
	}
	if (err) {
		ended(&outgoing);
		return;
	}
	outgoing.used_at = k_uptime_get();
	/* what it was opened for may be gone by now */
	proceed(&outgoing);
}

static void on_disconnected(struct bt_conn *conn, uint8_t reason)
{
	struct link *link = find_link(conn);

	ARG_UNUSED(reason);
	if (link) {
		ended(link);
	}
}

BT_CONN_CB_DEFINE(chaos_link_callbacks) = {
	.connected = on_connected,
	.disconnected = on_disconnected,
};
