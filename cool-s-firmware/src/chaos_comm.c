/*
 * See chaos_comm.h. Everything but the functions for scripts runs on the system
 * work queue, which also calls the Bluetooth callbacks.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "badge_settings.h"
#include "chaos_comm.h"
#include "chaos_link.h"
#include "script.h"
#include "script_share.h"

LOG_MODULE_REGISTER(chaos_comm, LOG_LEVEL_INF);

#define FORMAT_VERSION 1

/* how often the badge advertises, faster to be reached sooner if its script takes messages */
#define ADVERT_MS 500
#define ADVERT_MESSAGES_MS 200
#define SCAN_INTERVAL_MS 500
#define PAUSE_MS 1000

/* a badge not heard for this long is gone */
#define NEARBY_MS 15000
#define COUNT_MS 1000
#define RETRY_MS 5000
/* while something waits for a badge to be heard */
#define POLL_MS 100

/* a message that could not be sent for this long is dropped */
#define MESSAGE_MS 30000
#define MESSAGE_ENDED_MS 10000
/* between attempts to connect to the same badge */
#define TRY_AGAIN_MS 2000
/* a script goes to the badges heard in this time */
#define SHARE_LOOK_MS 20000
#define SHARE_TRIES 7

/* dB lost by the antenna compared to rev2's */
#define ANTENNA_LOSS (IS_ENABLED(CONFIG_SOC_NRF54LM20A) ? 0 : 8)
/* corrected signal strengths of proximity 0 and 100 */
#define FAR_DBM (-90)
#define NEAR_DBM (-50)

/* with version and correction */
static const uint8_t advert_data[] = {CHAOS_UUID_SERVICE, FORMAT_VERSION, ANTENNA_LOSS};
#define UUID_SIZE BT_UUID_SIZE_128

static struct bt_le_ext_adv *advert;
static uint8_t advert_id; /* identity of its address */
static uint32_t advert_ms; /* its interval, 0 if off */

/* messages waiting to be sent, oldest first, each followed by its data */
struct waiting {
	bt_addr_le_t addr;
	uint8_t len;
	int64_t until; /* uptime in ms */
} __packed;
static uint8_t outbox[2048];
static size_t outbox_len;
/* uptime in ms until which scanning is paused */
static int64_t paused_until;
/* for the outbox and paused_until */
static K_MUTEX_DEFINE(lock);

/* messages received */
K_MSGQ_DEFINE(inbox, sizeof(struct chaos_message), 8, 1);

/* scripts read these with the scheduler locked */
struct peer {
	bt_addr_le_t addr;
	bool nearby: 1;
	bool connectable: 1;
	bool served: 1; /* with the script being sent */
	uint8_t tries: 3; /* to connect in a row */
	uint32_t seen; /* uptime in ms */
	float strength; /* average signal strength in dBm, corrected for both antennas */
};
static struct peer peers[CHAOS_BADGES_MAX];

enum {
	LISTEN_NEARBY = BIT(0),
	LISTEN_MESSAGES = BIT(1),
};
static atomic_t listening;
static atomic_t forget_peers;
/* number of badges, and the proximity of the closest from bit 8 on */
static atomic_t nearby_state;

/* uptimes in ms */
static int64_t try_again_at;
static int64_t link_at;
static struct {
	bool active;
	int64_t look_until;
} share;

static void update(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(update_work, update);

/* ---- badges ---- */

static struct peer *find_peer(const bt_addr_le_t *addr)
{
	for (size_t i = 0; i < ARRAY_SIZE(peers); i++) {
		if (peers[i].nearby && bt_addr_le_eq(&peers[i].addr, addr)) {
			return &peers[i];
		}
	}
	return NULL;
}

/* NULL if there are too many */
static struct peer *add_peer(const bt_addr_le_t *addr)
{
	for (size_t i = 0; i < ARRAY_SIZE(peers); i++) {
		if (!peers[i].nearby) {
			peers[i] = (struct peer){.addr = *addr};
			return &peers[i];
		}
	}
	return NULL;
}

static int peer_proximity(const struct peer *peer)
{
	return CLAMP((peer->strength - FAR_DBM) * 100 / (NEAR_DBM - FAR_DBM), 0, 100);
}

/* Nobody leaves while deaf */
static void look_around(bool deaf)
{
	uint32_t now = k_uptime_get_32();
	int count = 0;
	int closest = 0;

	for (size_t i = 0; i < ARRAY_SIZE(peers); i++) {
		struct peer *peer = &peers[i];

		if (peer->nearby && deaf) {
			peer->seen = now;
		}
		peer->nearby = peer->nearby && now - peer->seen < NEARBY_MS;
		if (peer->nearby) {
			count++;
			closest = MAX(closest, peer_proximity(peer));
		}
	}

	atomic_val_t state = count | closest << 8;

	if (atomic_set(&nearby_state, state) != state) {
		script_wake();
	}
}

/* What follows the service UUID in an advertisement. NULL if it is not from a badge. */
static const uint8_t *find_payload(const uint8_t *data, size_t size, size_t *len)
{
	size_t i = 0;

	/* structures of length, type and data */
	while (i < size && data[i] && i + data[i] < size) {
		if (data[i] > UUID_SIZE && data[i + 1] == BT_DATA_SVC_DATA128 &&
		    memcmp(&data[i + 2], advert_data, UUID_SIZE) == 0) {
			*len = data[i] - 1 - UUID_SIZE;
			return &data[i + 2 + UUID_SIZE];
		}
		i += 1 + data[i];
	}
	return NULL;
}

static void scan_received(const struct bt_le_scan_recv_info *info, struct net_buf_simple *buf)
{
	size_t len;
	const uint8_t *payload = find_payload(buf->data, buf->len, &len);

	if (!payload || bt_addr_le_eq(info->addr, BT_ADDR_LE_ANY) || atomic_get(&forget_peers)) {
		return;
	}
	struct peer *peer = find_peer(info->addr);
	bool readable = len >= 2 && payload[0] == FORMAT_VERSION;
	float strength = info->rssi + ANTENNA_LOSS + (readable ? (int8_t)payload[1] : 0);

	if (peer) {
		peer->strength += (strength - peer->strength) / 4;
	} else {
		peer = add_peer(info->addr);
		if (!peer) {
			return;
		}
		peer->strength = strength;
		peer->nearby = true;
	}
	peer->seen = k_uptime_get_32();
	peer->connectable = info->adv_props & BT_GAP_ADV_PROP_CONNECTABLE;
	look_around(false);
}

static struct bt_le_scan_cb scan_callbacks = {
	.recv = scan_received,
};

void chaos_comm_listen(bool nearby, bool messages)
{
	atomic_val_t wanted = (nearby ? LISTEN_NEARBY : 0) | (messages ? LISTEN_MESSAGES : 0);
	atomic_val_t before = atomic_get(&listening);

	if (wanted == before) {
		return;
	}
	if (!before) {
		atomic_set(&forget_peers, 1);
		atomic_set(&nearby_state, 0);
	}
	if (!(before & LISTEN_MESSAGES)) {
		k_msgq_purge(&inbox);
	}
	atomic_set(&listening, wanted);
	k_work_reschedule(&update_work, K_NO_WAIT);
}

int chaos_comm_nearby(int *proximity)
{
	atomic_val_t state = atomic_get(&nearby_state);

	*proximity = state >> 8;
	return state & 0xff;
}

size_t chaos_comm_badges(struct chaos_badge *out, size_t max)
{
	size_t count = 0;

	k_sched_lock();
	for (size_t i = 0; i < ARRAY_SIZE(peers) && count < max; i++) {
		if (peers[i].nearby) {
			out[count++] = (struct chaos_badge){peers[i].addr,
							    peer_proximity(&peers[i])};
		}
	}
	k_sched_unlock();
	return count;
}

int chaos_comm_proximity(const bt_addr_le_t *addr)
{
	int proximity = 0;

	k_sched_lock();
	struct peer *peer = find_peer(addr);

	if (peer) {
		proximity = peer_proximity(peer);
	}
	k_sched_unlock();
	return proximity;
}

/* ---- messages ---- */

/* The connection of an app, unref it. NULL for a badge. */
static struct bt_conn *find_app(const bt_addr_le_t *addr)
{
	struct bt_conn *conn = bt_conn_lookup_addr_le(BT_ID_DEFAULT, addr);

	if (conn && chaos_comm_owns(conn)) {
		bt_conn_unref(conn);
		conn = NULL;
	}
	return conn;
}

static bool in_reach(const bt_addr_le_t *addr)
{
	struct bt_conn *app = find_app(addr);
	bool found = app;

	if (app) {
		bt_conn_unref(app);
	}
	k_sched_lock();
	found = found || find_peer(addr) || chaos_link_connected(addr);
	k_sched_unlock();
	return found;
}

/* The message at an offset, which moves on to the next. NULL at the end. */
static struct waiting *next_waiting(size_t *offset)
{
	struct waiting *message = (struct waiting *)&outbox[*offset];

	if (*offset == outbox_len) {
		return NULL;
	}
	*offset += sizeof(*message) + message->len;
	return message;
}

/* end: the offset after it */
static void remove_waiting(size_t *end)
{
	size_t offset = 0;
	size_t start;

	do {
		start = offset;
		next_waiting(&offset);
	} while (offset < *end);
	memmove(&outbox[start], &outbox[offset], outbox_len - offset);
	outbox_len -= offset - start;
	*end = start;
}

/* The oldest message for an address, end is the offset after it */
static struct waiting *find_waiting(const bt_addr_le_t *addr, size_t *end)
{
	struct waiting *message;

	*end = 0;
	while ((message = next_waiting(end))) {
		if (bt_addr_le_eq(&message->addr, addr)) {
			return message;
		}
	}
	return NULL;
}

bool chaos_comm_send(const bt_addr_le_t *addr, const void *data, size_t len)
{
	struct waiting message = {*addr, len, k_uptime_get() + MESSAGE_MS};
	bool room;

	if (!badge_settings_chaos_comm() || len > CHAOS_DATA_MAX || !in_reach(addr)) {
		return false;
	}
	k_mutex_lock(&lock, K_FOREVER);
	room = sizeof(message) + len <= sizeof(outbox) - outbox_len;
	if (room) {
		memcpy(&outbox[outbox_len], &message, sizeof(message));
		memcpy(&outbox[outbox_len + sizeof(message)], data, len);
		outbox_len += sizeof(message) + len;
	}
	k_mutex_unlock(&lock);
	k_work_reschedule(&update_work, K_NO_WAIT);
	return room;
}

int chaos_comm_next_message(const bt_addr_le_t *addr, uint8_t *data)
{
	size_t end;
	int len = -1;

	k_mutex_lock(&lock, K_FOREVER);
	struct waiting *message = find_waiting(addr, &end);

	if (message) {
		len = message->len;
		memcpy(data, message + 1, len);
	}
	k_mutex_unlock(&lock);
	return len;
}

void chaos_comm_message_done(const bt_addr_le_t *addr)
{
	size_t end;

	k_mutex_lock(&lock, K_FOREVER);
	if (find_waiting(addr, &end)) {
		remove_waiting(&end);
	}
	k_mutex_unlock(&lock);
	chaos_comm_update();
}

bool chaos_comm_receive(struct chaos_message *out)
{
	return k_msgq_get(&inbox, out, K_NO_WAIT) == 0;
}

void chaos_comm_script_ended(void)
{
	int64_t end = k_uptime_get() + MESSAGE_ENDED_MS;
	struct waiting *message;
	size_t offset = 0;

	chaos_comm_listen(false, false);
	k_mutex_lock(&lock, K_FOREVER);
	while ((message = next_waiting(&offset))) {
		message->until = MIN(message->until, end);
	}
	k_mutex_unlock(&lock);
	k_work_reschedule(&update_work, K_NO_WAIT);
}

/* ---- the service ---- */

/* The address of what is at the other end */
static bt_addr_le_t sender_of(struct bt_conn *conn)
{
	bt_addr_le_t addr = *bt_conn_get_dst(conn);
	struct bt_conn_info info;

	/* a badge connects with its other address, see chaos_comm_start() */
	if (chaos_comm_owns(conn) && bt_conn_get_info(conn, &info) == 0 &&
	    info.role == BT_CONN_ROLE_PERIPHERAL) {
		addr.a.val[5] ^= 1;
	}
	return addr;
}

/* A connected app takes the oldest message for it */
static ssize_t read_message(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
			    uint16_t len, uint16_t offset)
{
	bt_addr_le_t addr = sender_of(conn);
	uint8_t data[CHAOS_DATA_MAX];
	int size = chaos_comm_next_message(&addr, data);
	ssize_t rc = bt_gatt_attr_read(conn, attr, buf, len, offset, data, MAX(size, 0));

	/* longer ones take several reads */
	if (size >= 0 && rc >= 0 && offset + rc == size) {
		chaos_comm_message_done(&addr);
	}
	return rc;
}

static ssize_t write_message(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
			     uint16_t len, uint16_t offset, uint8_t flags)
{
	struct chaos_message message = {.sender = sender_of(conn), .len = len};

	ARG_UNUSED(attr);
	ARG_UNUSED(flags);

	chaos_link_used(conn);
	if (offset != 0) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
	}
	if (len > CHAOS_DATA_MAX) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
	}
	if (!badge_settings_chaos_comm() || !(atomic_get(&listening) & LISTEN_MESSAGES)) {
		return BT_GATT_ERR(CHAOS_NOT_WANTED);
	}
	memcpy(message.data, buf, len);
	if (k_msgq_put(&inbox, &message, K_NO_WAIT) != 0) {
		return BT_GATT_ERR(CHAOS_BUSY);
	}
	script_wake();
	return len;
}

static ssize_t write_script(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
			    uint16_t len, uint16_t offset, uint8_t flags)
{
	ARG_UNUSED(attr);
	ARG_UNUSED(flags);

	chaos_link_used(conn);
	if (offset != 0) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
	}
	enum chaos_answer answer = script_share_receive(conn, buf, len);

	return answer == CHAOS_OK ? len : BT_GATT_ERR(answer);
}

/* Services are in the order of their names, this one is last to not move the others */
BT_GATT_SERVICE_DEFINE(
	zz_chaos_comm, BT_GATT_PRIMARY_SERVICE(BT_UUID_DECLARE_128(CHAOS_UUID_SERVICE)),
	BT_GATT_CHARACTERISTIC(BT_UUID_DECLARE_128(CHAOS_UUID_MESSAGE),
			       BT_GATT_CHRC_READ | BT_GATT_CHRC_WRITE |
				       BT_GATT_CHRC_WRITE_WITHOUT_RESP | BT_GATT_CHRC_NOTIFY,
			       BT_GATT_PERM_READ | BT_GATT_PERM_WRITE, read_message, write_message,
			       NULL),
	BT_GATT_CCC(NULL, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),
	BT_GATT_CUD("Cool Chaos Communication", BT_GATT_PERM_READ),
	BT_GATT_CHARACTERISTIC(BT_UUID_DECLARE_128(CHAOS_UUID_SCRIPT), BT_GATT_CHRC_WRITE,
			       BT_GATT_PERM_WRITE, NULL, write_script, NULL),
	BT_GATT_CUD("Cool Chaos Script", BT_GATT_PERM_READ));
#define MESSAGE_ATTR (&zz_chaos_comm.attrs[2])

/* Apps that do not subscribe have to read theirs */
static void notify_apps(void)
{
	struct waiting *message;
	size_t offset = 0;

	k_mutex_lock(&lock, K_FOREVER);
	while ((message = next_waiting(&offset))) {
		struct bt_conn *app = find_app(&message->addr);

		if (!app) {
			continue;
		}
		if (bt_gatt_is_subscribed(app, MESSAGE_ATTR, BT_GATT_CCC_NOTIFY) &&
		    bt_gatt_notify(app, MESSAGE_ATTR, message + 1, message->len) == 0) {
			remove_waiting(&offset);
		}
		bt_conn_unref(app);
	}
	k_mutex_unlock(&lock);
}

/* ---- connections ---- */

bool chaos_comm_owns(struct bt_conn *conn)
{
	struct bt_conn_info info;

	return bt_conn_get_info(conn, &info) == 0 &&
	       (info.role == BT_CONN_ROLE_CENTRAL || info.id != BT_ID_DEFAULT);
}

bool chaos_comm_wants_script(const bt_addr_le_t *addr, bool *fast)
{
	struct peer *peer = share.active ? find_peer(addr) : NULL;

	*fast = peer && peer->tries == 0;
	return peer && !peer->served && peer->tries < SHARE_TRIES;
}

void chaos_comm_script_done(const bt_addr_le_t *addr)
{
	struct peer *peer = find_peer(addr);

	if (peer) {
		peer->served = true;
	}
}

void chaos_comm_link_ended(const bt_addr_le_t *addr, bool connected)
{
	int64_t now = k_uptime_get();
	struct peer *peer = find_peer(addr);

	if (peer) {
		peer->tries = connected && (peer->served || !share.active)
				      ? 0 : MIN(peer->tries + 1, SHARE_TRIES);
	}
	try_again_at = now + TRY_AGAIN_MS;
	share.look_until += now - link_at;
}

static struct peer *better_target(struct peer *peer, struct peer *than)
{
	if (!peer || !peer->connectable || chaos_link_connected(&peer->addr) ||
	    (peer->tries && k_uptime_get() < try_again_at)) {
		return than;
	}
	return !than || peer->tries < than->tries ||
			       (peer->tries == than->tries && peer->strength > than->strength)
		       ? peer : than;
}

/* The badge to connect to next, NULL if there is none for now */
static struct peer *find_target(void)
{
	struct peer *target = NULL;
	struct waiting *message;
	size_t offset = 0;
	bool fast;

	k_mutex_lock(&lock, K_FOREVER);
	while ((message = next_waiting(&offset))) {
		target = better_target(find_peer(&message->addr), target);
	}
	k_mutex_unlock(&lock);
	for (size_t i = 0; i < ARRAY_SIZE(peers) && share.active; i++) {
		if (peers[i].nearby && chaos_comm_wants_script(&peers[i].addr, &fast)) {
			target = better_target(&peers[i], target);
		}
	}
	return target;
}

static void advert_connected(struct bt_le_ext_adv *adv, struct bt_le_ext_adv_connected_info *info)
{
	ARG_UNUSED(adv);
	/* this stops it */
	advert_ms = 0;
	chaos_link_accept(info->conn);
	chaos_comm_update();
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	ARG_UNUSED(reason);
	script_share_disconnected(conn);
}

BT_CONN_CB_DEFINE(chaos_comm_conn_callbacks) = {
	.disconnected = disconnected,
	.recycled = chaos_comm_update,
};

/* ---- radio ---- */

static int start_advertising(uint32_t interval_ms, bool connectable)
{
	/* on LE Coded for its range */
	struct bt_le_adv_param param = BT_LE_ADV_PARAM_INIT(
		BT_LE_ADV_OPT_EXT_ADV | BT_LE_ADV_OPT_USE_IDENTITY | BT_LE_ADV_OPT_CODED |
			(connectable ? BT_LE_ADV_OPT_CONN : 0),
		BT_GAP_MS_TO_ADV_INTERVAL(interval_ms), BT_GAP_MS_TO_ADV_INTERVAL(interval_ms),
		NULL);
	int rc;

	param.id = advert_id;
	rc = bt_le_ext_adv_update_param(advert, &param);
	return rc ? rc : bt_le_ext_adv_start(advert, BT_LE_EXT_ADV_START_DEFAULT);
}

/* An interval of 0 turns it off */
static int set_advertising(uint32_t interval_ms, bool connectable)
{
	static bool current;
	int rc = 0;

	if (interval_ms == advert_ms && (!interval_ms || connectable == current)) {
		return 0;
	}
	if (advert_ms) {
		rc = bt_le_ext_adv_stop(advert);
		if (rc) {
			return rc;
		}
		advert_ms = 0;
	}
	if (interval_ms) {
		current = connectable;
		rc = start_advertising(interval_ms, connectable);
		if (rc == -ENOMEM && connectable) {
			/* until the last connection is cleaned up */
			current = false;
			rc = start_advertising(interval_ms, false);
		}
		if (rc == 0) {
			advert_ms = interval_ms;
		}
	}
	return rc;
}

static int set_scanning(bool on)
{
	static const struct bt_le_scan_param param = BT_LE_SCAN_PARAM_INIT(
		BT_LE_SCAN_TYPE_PASSIVE, BT_LE_SCAN_OPT_CODED | BT_LE_SCAN_OPT_NO_1M,
		BT_GAP_MS_TO_SCAN_INTERVAL(SCAN_INTERVAL_MS),
		BT_GAP_MS_TO_SCAN_WINDOW(SCAN_INTERVAL_MS));
	static bool current;
	int rc;

	if (on == current) {
		return 0;
	}
	rc = on ? bt_le_scan_start(&param, NULL) : bt_le_scan_stop();
	if (rc == 0) {
		current = on;
	}
	return rc;
}

/* Whether a badge can still get the script, also if it has to wait for the next attempt */
static bool share_unfinished(void)
{
	bool fast;

	for (size_t i = 0; i < ARRAY_SIZE(peers); i++) {
		if (peers[i].nearby && peers[i].connectable &&
		    chaos_comm_wants_script(&peers[i].addr, &fast)) {
			return true;
		}
	}
	return false;
}

static void update_share(int64_t now)
{
	if (share.active && now >= share.look_until && !chaos_link_sharing() &&
	    !share_unfinished()) {
		script_share_sent();
	}
	if (script_share_sending() == share.active) {
		return;
	}
	share.active = !share.active;
	share.look_until = now + SHARE_LOOK_MS;
	for (size_t i = 0; i < ARRAY_SIZE(peers); i++) {
		peers[i].served = false;
		peers[i].tries = 0;
	}
}

/* Removes messages that waited too long, returns when to do that again */
static int64_t expire_messages(int64_t now)
{
	int64_t next = INT64_MAX;
	struct waiting *message;
	size_t offset = 0;

	k_mutex_lock(&lock, K_FOREVER);
	while ((message = next_waiting(&offset))) {
		if (message->until <= now) {
			LOG_INF("Message not sent");
			remove_waiting(&offset);
		} else {
			next = MIN(next, message->until);
		}
	}
	k_mutex_unlock(&lock);
	return next;
}

/* Does what is due: connects, sends, counts badges and turns the radio on and off as needed */
static void update(struct k_work *work)
{
	int64_t now = k_uptime_get();
	int64_t next;
	bool on = badge_settings_chaos_comm();
	atomic_val_t listen = on ? atomic_get(&listening) : 0;
	struct peer *target;
	bool active;
	bool connect;
	bool scan;
	int rc;

	ARG_UNUSED(work);
	if (!advert) {
		return;
	}
	if (!on) {
		script_share_stop();
		chaos_link_close();
	}
	next = expire_messages(on ? now : INT64_MAX);
	notify_apps();
	update_share(now);
	active = listen || share.active || outbox_len;
	if (atomic_clear(&forget_peers) || !active) {
		k_sched_lock();
		memset(peers, 0, sizeof(peers));
		k_sched_unlock();
	}
	target = find_target();
	chaos_link_run(target, &next);
	connect = target && !chaos_link_outgoing();

	k_mutex_lock(&lock, K_FOREVER);
	scan = active && now >= paused_until && !connect && !chaos_link_connecting() &&
	       !chaos_link_sharing() && !script_share_receiving();
	if (now < paused_until) {
		next = MIN(next, paused_until);
	}
	k_mutex_unlock(&lock);

	rc = set_advertising(!on ? 0 : listen & LISTEN_MESSAGES ? ADVERT_MESSAGES_MS : ADVERT_MS,
			     (badge_settings_receive_scripts() || listen & LISTEN_MESSAGES) &&
				     !chaos_link_visited());
	if (rc == 0) {
		rc = set_scanning(scan);
	}
	if (rc) {
		LOG_ERR("Bluetooth error %d", rc);
		next = MIN(next, now + RETRY_MS);
	} else if (connect) {
		link_at = now;
		/* fails while an earlier connection is cleaned up */
		rc = chaos_link_connect(&target->addr);
		if (rc && rc != -ENOMEM) {
			LOG_ERR("Could not connect: %d", rc);
		}
	}

	look_around(!scan);
	if (listen) {
		next = MIN(next, now + COUNT_MS);
	}
	if (share.active || outbox_len || script_share_receiving()) {
		next = MIN(next, now + POLL_MS);
	}
	if (next != INT64_MAX) {
		k_work_schedule(&update_work, K_TIMEOUT_ABS_MS(next));
	}
}

void chaos_comm_pause(void)
{
	k_mutex_lock(&lock, K_FOREVER);
	paused_until = k_uptime_get() + PAUSE_MS;
	k_mutex_unlock(&lock);
	k_work_reschedule(&update_work, K_NO_WAIT);
}

void chaos_comm_update(void)
{
	k_work_reschedule(&update_work, K_NO_WAIT);
}

void chaos_comm_start(void)
{
	static const struct bt_data data = BT_DATA(BT_DATA_SVC_DATA128, advert_data,
						   sizeof(advert_data));
	static const struct bt_le_ext_adv_cb callbacks = {.connected = advert_connected};
	struct bt_le_adv_param param = *BT_LE_EXT_ADV_NCONN_IDENTITY;
	struct bt_le_ext_adv *created;
	bt_addr_le_t addr;
	size_t count = 1;
	int rc;

	/* phones would mix up two different advertisements from the same address */
	bt_id_get(&addr, &count);
	addr.a.val[5] ^= 1;
	rc = bt_id_create(&addr, NULL);
	if (rc >= 0) {
		advert_id = rc;
		param.id = advert_id;
		rc = bt_le_ext_adv_create(&param, &callbacks, &created);
	}
	if (rc == 0) {
		rc = bt_le_ext_adv_set_data(created, &data, 1, NULL, 0);
	}
	if (rc) {
		LOG_ERR("Could not set up the advertisement: %d", rc);
		return;
	}
	advert = created;
	bt_le_scan_cb_register(&scan_callbacks);
	chaos_comm_update();
}
