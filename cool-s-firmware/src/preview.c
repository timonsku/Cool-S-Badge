#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include "preview.h"
#include "script_share.h"

#define IDLE_MS 5000

/* Static, so it cannot exhaust the heap */
static uint8_t buffer[PREVIEW_BUFFER_SIZE];
static size_t size;
static size_t received;
/* uptime in ms, 0 for never */
static int64_t used_at;
static K_MUTEX_DEFINE(lock);

void preview_in_use(void)
{
	k_mutex_lock(&lock, K_FOREVER);
	used_at = k_uptime_get();
	k_mutex_unlock(&lock);
}

int preview_receive(uint32_t off, uint32_t len, const uint8_t *data, size_t n)
{
	int rc = -EINVAL;

	if (off == 0) {
		if (len == 0 || len > PREVIEW_MAX) {
			return -EFBIG;
		}
		/* before taking the buffer back, so that it is not lent again */
		preview_in_use();
		if (IS_ENABLED(CONFIG_BADGE_CHAOS_COMM) && !script_share_stop()) {
			return -EBUSY;
		}
	}

	k_mutex_lock(&lock, K_FOREVER);
	if (off == 0) {
		size = len;
		received = 0;
	}
	if (received < size && off == received && n <= size - received) {
		memcpy(&buffer[off], data, n);
		received += n;
		used_at = k_uptime_get();
		rc = received;
	}
	k_mutex_unlock(&lock);
	if (rc >= 0 && (size_t)rc == size) {
		display_preview_play();
	}
	return rc;
}

void preview_end(void)
{
	k_mutex_lock(&lock, K_FOREVER);
	size = received = 0;
	used_at = 0;
	k_mutex_unlock(&lock);
	display_preview_end();
}

const uint8_t *preview_data(size_t *len)
{
	*len = size;
	return size && received == size ? buffer : NULL;
}

uint8_t *preview_lend(void)
{
	uint8_t *lent = NULL;

	k_mutex_lock(&lock, K_FOREVER);
	if (!used_at || k_uptime_get() - used_at >= IDLE_MS) {
		size = received = 0;
		used_at = 0;
		lent = buffer;
	}
	k_mutex_unlock(&lock);
	return lent;
}
