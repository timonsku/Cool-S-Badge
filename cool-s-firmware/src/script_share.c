/* See script_share.h */

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <psa/crypto.h>
#include <zephyr/fs/fs.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>

#include "chaos_comm.h"
#include "media_files.h"
#include "preview.h"
#include "script.h"
#include "deflate.h"
#include "script_share.h"

LOG_MODULE_REGISTER(script_share, LOG_LEVEL_INF);

#define FOLDER MEDIA_ROOT "/py"

/* without the name */
#define OFFER_HEADER (SCRIPT_HASH_LEN + 4)
/* another connection can take over from one that was quiet for this long */
#define QUIET_MS 15000

static enum {
	IDLE,
	SENDING,
	RECEIVING,
	READY, /* received, until script_share_done() */
} state;
static struct shared_script current;
/* lent by preview.c unless IDLE */
static uint8_t *buffer;
static size_t sent_size; /* less than its size if it is compressed */
/* the script being received */
static const void *source;
static size_t received;
static int64_t received_at; /* uptime in ms */
static K_MUTEX_DEFINE(lock);

static struct {
	uint8_t hash[SCRIPT_HASH_LEN];
	uint8_t rejections;
	bool broken;
} remembered[8];

static bool hash_data(const void *data, size_t len, uint8_t *hash)
{
	size_t got;

	return psa_crypto_init() == PSA_SUCCESS &&
	       psa_hash_compute(PSA_ALG_SHA_256, data, len, hash, SCRIPT_HASH_LEN, &got) ==
		       PSA_SUCCESS;
}

/* ---- sending ---- */

static int load_script(void)
{
	uint8_t hash[SCRIPT_HASH_LEN];
	int rc = script_copy(buffer, PREVIEW_MAX, &current.size, current.name,
			     sizeof(current.name));

	if (rc) {
		return rc;
	}
	if (!hash_data(buffer, current.size, hash) || !script_is(hash)) {
		return -ESTALE;
	}
	memcpy(current.hash, hash, sizeof(hash));
	return 0;
}

int script_share_start(void)
{
	int rc;

	if (!badge_settings_chaos_comm()) {
		return -EACCES;
	}
	k_mutex_lock(&lock, K_FOREVER);
	if (state == SENDING || state == READY) {
		rc = -EBUSY;
		goto out;
	}
	state = IDLE;
	buffer = preview_lend();
	if (!buffer) {
		rc = -EBUSY;
		goto out;
	}
	rc = load_script();
	if (rc) {
		goto out;
	}
	memmove(&buffer[PREVIEW_BUFFER_SIZE - current.size], buffer, current.size);
	sent_size = deflate_pack(buffer, PREVIEW_BUFFER_SIZE, current.size);
	if (!sent_size) {
		rc = load_script();
		if (rc) {
			goto out;
		}
		sent_size = current.size;
	}
	state = SENDING;
	LOG_INF("Sending %s, %zu of %zu bytes", current.name, sent_size, current.size);
out:
	k_mutex_unlock(&lock);
	if (rc == 0) {
		chaos_comm_update();
	}
	return rc;
}

bool script_share_sending(void)
{
	return state == SENDING;
}

size_t script_share_offer(uint8_t *out)
{
	size_t len = strlen(current.name);

	memcpy(out, current.hash, SCRIPT_HASH_LEN);
	sys_put_le16(current.size, &out[SCRIPT_HASH_LEN]);
	sys_put_le16(sent_size, &out[SCRIPT_HASH_LEN + 2]);
	memcpy(&out[OFFER_HEADER], current.name, len);
	return OFFER_HEADER + len;
}

const uint8_t *script_share_data(size_t *len)
{
	*len = sent_size;
	return state == SENDING ? buffer : NULL;
}

void script_share_sent(void)
{
	k_mutex_lock(&lock, K_FOREVER);
	if (state == SENDING) {
		state = IDLE;
	}
	k_mutex_unlock(&lock);
}

/* ---- receiving ---- */

/* The entry of a script, a new one replaces the oldest */
static size_t remember(const uint8_t *hash)
{
	const size_t last = ARRAY_SIZE(remembered) - 1;

	for (size_t i = 0; i <= last; i++) {
		if (memcmp(remembered[i].hash, hash, SCRIPT_HASH_LEN) == 0) {
			return i;
		}
	}
	memmove(&remembered[0], &remembered[1], last * sizeof(remembered[0]));
	memset(&remembered[last], 0, sizeof(remembered[last]));
	memcpy(remembered[last].hash, hash, SCRIPT_HASH_LEN);
	return last;
}

static bool is_broken(const uint8_t *hash)
{
	for (size_t i = 0; i < ARRAY_SIZE(remembered); i++) {
		if (remembered[i].broken && memcmp(remembered[i].hash, hash, SCRIPT_HASH_LEN) == 0) {
			return true;
		}
	}
	return false;
}

static bool file_is(const char *name, const uint8_t *hash)
{
	char path[MEDIA_PATH_MAX];
	uint8_t chunk[256];
	struct fs_file_t file;
	psa_hash_operation_t sha = PSA_HASH_OPERATION_INIT;
	ssize_t got;
	bool same = false;

	if (snprintf(path, sizeof(path), FOLDER "/%s", name) >= (int)sizeof(path)) {
		return false;
	}
	fs_file_t_init(&file);
	if (fs_open(&file, path, FS_O_READ) < 0) {
		return false;
	}
	if (psa_crypto_init() == PSA_SUCCESS &&
	    psa_hash_setup(&sha, PSA_ALG_SHA_256) == PSA_SUCCESS) {
		while ((got = fs_read(&file, chunk, sizeof(chunk))) > 0 &&
		       psa_hash_update(&sha, chunk, got) == PSA_SUCCESS) {
		}
		same = got == 0 && psa_hash_verify(&sha, hash, SCRIPT_HASH_LEN) == PSA_SUCCESS;
		psa_hash_abort(&sha);
	}
	fs_close(&file);
	return same;
}

static bool is_saved(const uint8_t *hash, size_t size)
{
	struct fs_dir_t dir;
	struct fs_dirent entry;
	bool found = false;

	fs_dir_t_init(&dir);
	if (fs_opendir(&dir, FOLDER) < 0) {
		return false;
	}
	while (!found && fs_readdir(&dir, &entry) == 0 && entry.name[0]) {
		found = entry.type == FS_DIR_ENTRY_FILE && entry.size == size &&
			file_is(entry.name, hash);
	}
	fs_closedir(&dir);
	return found;
}

static bool wanted(const struct shared_script *script)
{
	const char *why = script_is(script->hash)                           ? "running" :
			  badge_settings_script_blocked(script->hash)       ? "blocked" :
			  is_broken(script->hash)                           ? "broken" :
			  is_saved(script->hash, script->size)              ? "saved" : NULL;

	if (why) {
		LOG_INF("Not taking %s, it is %s", script->name, why);
	}
	return !why;
}

static enum chaos_answer take_offer(const void *conn, const uint8_t *data, size_t len)
{
	struct shared_script offer = {0};
	size_t name_len = len - OFFER_HEADER;
	size_t sent;

	if (len <= OFFER_HEADER || name_len > SCRIPT_NAME_MAX ||
	    !badge_script_name_valid(&data[OFFER_HEADER], name_len)) {
		return CHAOS_DAMAGED;
	}
	memcpy(offer.hash, data, SCRIPT_HASH_LEN);
	memcpy(offer.name, &data[OFFER_HEADER], name_len);
	offer.size = sys_get_le16(&data[SCRIPT_HASH_LEN]);
	sent = sys_get_le16(&data[SCRIPT_HASH_LEN + 2]);
	if (sent == 0 || sent > offer.size || offer.size > PREVIEW_MAX) {
		return CHAOS_DAMAGED;
	}
	if (!wanted(&offer)) {
		return CHAOS_NOT_WANTED;
	}
	if (state != IDLE) {
		return CHAOS_BUSY;
	}
	buffer = preview_lend();
	if (!buffer) {
		return CHAOS_BUSY;
	}
	current = offer;
	sent_size = sent;
	source = conn;
	received = 0;
	received_at = k_uptime_get();
	state = RECEIVING;
	LOG_INF("Receiving %s", current.name);
	return CHAOS_OK;
}

static bool unpack(void)
{
	uint8_t hash[SCRIPT_HASH_LEN];

	if (sent_size < current.size) {
		memmove(&buffer[PREVIEW_BUFFER_SIZE - sent_size], buffer, sent_size);
		if (deflate_unpack(buffer, PREVIEW_BUFFER_SIZE, sent_size) != current.size) {
			return false;
		}
	}
	return hash_data(buffer, current.size, hash) && !memcmp(hash, current.hash, sizeof(hash));
}

static enum chaos_answer take_data(const uint8_t *data, size_t len)
{
	if (len > sent_size - received) {
		state = IDLE;
		return CHAOS_DAMAGED;
	}
	memcpy(&buffer[received], data, len);
	received += len;
	received_at = k_uptime_get();
	if (received < sent_size) {
		return CHAOS_OK;
	}
	if (!unpack()) {
		LOG_WRN("%s arrived damaged", current.name);
		state = IDLE;
		return CHAOS_DAMAGED;
	}
	state = READY;
	display_script_received();
	return CHAOS_OK;
}

enum chaos_answer script_share_receive(const void *conn, const uint8_t *data, size_t len)
{
	enum chaos_answer answer;

	if (!badge_settings_chaos_comm() || !badge_settings_receive_scripts()) {
		return CHAOS_NOT_WANTED;
	}
	k_mutex_lock(&lock, K_FOREVER);
	if (state == RECEIVING && k_uptime_get() - received_at >= QUIET_MS) {
		state = IDLE;
	}
	answer = state == RECEIVING && source == conn ? take_data(data, len)
						      : take_offer(conn, data, len);
	k_mutex_unlock(&lock);
	return answer;
}

void script_share_disconnected(const void *conn)
{
	k_mutex_lock(&lock, K_FOREVER);
	if (state == RECEIVING && source == conn) {
		LOG_INF("%s did not arrive completely", current.name);
		state = IDLE;
	}
	k_mutex_unlock(&lock);
}

bool script_share_receiving(void)
{
	return state == RECEIVING;
}

/* ---- for the rest of the firmware ---- */

bool script_share_stop(void)
{
	bool stopped;
	bool was_sending;

	k_mutex_lock(&lock, K_FOREVER);
	was_sending = state == SENDING;
	stopped = state != READY;
	if (stopped) {
		state = IDLE;
	}
	k_mutex_unlock(&lock);
	if (was_sending) {
		chaos_comm_update();
	}
	return stopped;
}

const uint8_t *script_share_received(struct shared_script *out)
{
	const uint8_t *data = NULL;

	k_mutex_lock(&lock, K_FOREVER);
	if (state == READY) {
		*out = current;
		data = buffer;
	}
	k_mutex_unlock(&lock);
	return data;
}

void script_share_done(bool broken)
{
	k_mutex_lock(&lock, K_FOREVER);
	if (broken) {
		remembered[remember(current.hash)].broken = true;
	}
	state = IDLE;
	k_mutex_unlock(&lock);
}

void script_share_rejected(const struct shared_script *script)
{
	bool block;

	k_mutex_lock(&lock, K_FOREVER);
	size_t i = remember(script->hash);

	block = ++remembered[i].rejections >= 2;
	if (block) {
		/* starts over once it is off the blacklist */
		remembered[i].rejections = 0;
	}
	/* its own button handler may have started this */
	if (state == SENDING && memcmp(current.hash, script->hash, SCRIPT_HASH_LEN) == 0) {
		state = IDLE;
	}
	k_mutex_unlock(&lock);
	chaos_comm_update();
	LOG_INF("Rejected %s%s", script->name, block ? " twice, blocking it" : "");
	if (block) {
		badge_settings_block_script(script->name, strlen(script->name), script->hash);
	}
}
