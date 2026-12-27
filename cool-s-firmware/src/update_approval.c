/*
 * Firmware updates have to be approved on the badge by pressing each button
 * twice, as SMP needs no pairing and the signing key is public.
 *
 * Two slots (rev1): Both the first chunk of an upload and scheduling an image
 * to boot need approval. It is tied to the file's SHA-256, so interrupted
 * uploads can resume.
 *
 * Firmware loader (rev2, rev1's loader variant): The application takes no
 * images. Instead, restarting into the firmware loader needs approval, after
 * which the loader accepts any upload.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/mgmt/mcumgr/mgmt/mgmt.h>
#include <zephyr/mgmt/mcumgr/mgmt/callbacks.h>
#include <zephyr/mgmt/mcumgr/grp/img_mgmt/img_mgmt.h>
#include <zephyr/mgmt/mcumgr/grp/img_mgmt/img_mgmt_callbacks.h>
#ifdef CONFIG_MCUBOOT_BOOTLOADER_MODE_FIRMWARE_UPDATER
#include <zephyr/mgmt/mcumgr/grp/os_mgmt/os_mgmt_callbacks.h>
#include <zephyr/retention/bootmode.h>
#endif
#include <zephyr/logging/log.h>

#include "chaos_comm.h"
#include "update_approval.h"
#include "update_trial.h"

LOG_MODULE_REGISTER(update_approval);

#define PRESSES_PER_BUTTON	2
/* must be below the 40 seconds Nordic's apps wait */
#define APPROVAL_TIMEOUT	K_SECONDS(30)

/* hides the progress after this long without data */
#define PROGRESS_STALE_MS	5000

#define SHA256_LEN	32
#define SECTOR_SIZE	4096
#define UPLOAD_SLOT_ID	FIXED_PARTITION_ID(slot1_partition)
/* excludes MCUboot's trailer and the sector swap-using-move needs */
#define MAX_IMAGE_SIZE	(FIXED_PARTITION_SIZE(slot1_partition) - 2 * SECTOR_SIZE)

enum session {
	SESSION_NONE,		/* nothing approved since boot */
	SESSION_UPLOADING,	/* approved, not complete */
	SESSION_VERIFIED,	/* the slot holds what was approved */
};

static enum session session;
static uint8_t approved_sha[SHA256_LEN];
static size_t approved_size;

/* protects the state below, which is used from several threads */
static struct k_spinlock lock;
static K_SEM_DEFINE(answered, 0, 1);
static bool waiting;
static bool granted;
static uint8_t presses[UPDATE_APPROVAL_BUTTONS];
static uint8_t held;
/* 0 when not shown */
static uint32_t received_permille;
static int64_t received_at;

bool update_approval_waiting(void)
{
	k_spinlock_key_t key = k_spin_lock(&lock);
	bool result = waiting;

	k_spin_unlock(&lock, key);

	return result;
}

bool update_approval_button(unsigned int button, bool pressed)
{
	k_spinlock_key_t key = k_spin_lock(&lock);
	bool consumed = waiting;
	bool done = false;

	if (waiting && button < UPDATE_APPROVAL_BUTTONS) {
		if (pressed) {
			held |= BIT(button);
		} else if (held & BIT(button)) {
			/* count releases of presses that began during this prompt */
			held &= ~BIT(button);
			if (presses[button] < PRESSES_PER_BUTTON) {
				presses[button]++;
			}

			done = true;
			for (int i = 0; i < UPDATE_APPROVAL_BUTTONS; i++) {
				done = done && presses[i] >= PRESSES_PER_BUTTON;
			}
			if (done) {
				waiting = false;
				granted = true;
			}
		}
	}

	k_spin_unlock(&lock, key);

	if (done) {
		k_sem_give(&answered);
	}

	return consumed;
}

bool update_approval_progress(uint32_t *permille)
{
	k_spinlock_key_t key = k_spin_lock(&lock);
	bool active = received_at && k_uptime_get() - received_at < PROGRESS_STALE_MS;

	*permille = received_permille;
	k_spin_unlock(&lock, key);

	return active;
}

static void set_progress(size_t done, size_t total, bool active)
{
	k_spinlock_key_t key = k_spin_lock(&lock);

	received_permille = total ? MIN(1000, (uint32_t)((uint64_t)done * 1000 / total)) : 0;
	received_at = active ? k_uptime_get() : 0;
	k_spin_unlock(&lock, key);
}

static bool ask_for_presses(void)
{
	k_spinlock_key_t key = k_spin_lock(&lock);
	bool result;

	k_sem_reset(&answered);
	memset(presses, 0, sizeof(presses));
	held = 0;
	granted = false;
	waiting = true;
	k_spin_unlock(&lock, key);

	LOG_INF("Firmware update: waiting for each button to be pressed twice");
	(void)k_sem_take(&answered, APPROVAL_TIMEOUT);

	key = k_spin_lock(&lock);
	waiting = false;
	result = granted;
	k_spin_unlock(&lock, key);

	LOG_INF("Firmware update %s", result ? "approved" : "not approved");

	return result;
}

/* the requester is gone, so stop waiting */
static void cancel_on_disconnect(struct bt_conn *conn, uint8_t reason)
{
	ARG_UNUSED(reason);

	if (IS_ENABLED(CONFIG_BADGE_CHAOS_COMM) && chaos_comm_owns(conn)) {
		return;
	}
	if (update_approval_waiting()) {
		k_sem_give(&answered);
	}
}

BT_CONN_CB_DEFINE(approval_conn_callbacks) = {
	.disconnected = cancel_on_disconnect,
};

static int check_chunk(const struct img_mgmt_upload_req *req)
{
	if (req->off != 0) {
		if (session != SESSION_UPLOADING) {
			return MGMT_ERR_EACCESSDENIED;
		}
		set_progress(req->off + req->img_data.len, approved_size, true);
		return MGMT_ERR_EOK;
	}

	set_progress(0, 0, false);

	session = SESSION_NONE;

	if (req->image != 0 || req->data_sha.len != SHA256_LEN ||
	    req->size > MAX_IMAGE_SIZE || req->img_data.len > req->size) {
		LOG_WRN("Upload refused: needs a full SHA-256 and a size that fits");
		return MGMT_ERR_EINVAL;
	}

	if (!ask_for_presses()) {
		return MGMT_ERR_EACCESSDENIED;
	}

	memcpy(approved_sha, req->data_sha.value, SHA256_LEN);
	approved_size = req->size;
	session = SESSION_UPLOADING;
	set_progress(req->img_data.len, approved_size, true);

	return MGMT_ERR_EOK;
}

static void verify_upload(void)
{
	static uint8_t buf[512];
	const struct flash_area_check check = {
		.match = approved_sha,
		.clen = approved_size,
		.rbuf = buf,
		.rblen = sizeof(buf),
	};
	const struct flash_area *fa;

	if (session != SESSION_UPLOADING || flash_area_open(UPLOAD_SLOT_ID, &fa) != 0) {
		return;
	}

	if (flash_area_check_int_sha256(fa, &check) == 0) {
		session = SESSION_VERIFIED;
		LOG_INF("Uploaded image matches the approved one");
	} else {
		session = SESSION_NONE;
		LOG_ERR("Uploaded image is not the approved one, erasing it");
		/* invalidate the image by erasing its header */
		(void)flash_area_flatten(fa, 0, SECTOR_SIZE);
	}

	flash_area_close(fa);
}

static enum mgmt_cb_return on_image_event(uint32_t event, enum mgmt_cb_return prev_status,
					  int32_t *rc, uint16_t *group, bool *abort_more,
					  void *data, size_t data_size)
{
	if (event == MGMT_EVT_OP_IMG_MGMT_DFU_CHUNK) {
		const struct img_mgmt_upload_check *check = data;
		int err = check_chunk(check->req);

		if (err != MGMT_ERR_EOK) {
			/* ERROR_RC makes img_mgmt forget the upload, ERROR_ERR does not */
			*rc = err;
			return MGMT_CB_ERROR_RC;
		}
	} else if (event == MGMT_EVT_OP_IMG_MGMT_DFU_PENDING) {
		/* the last chunk was written */
		set_progress(0, 0, false);
		verify_upload();
	}

	return MGMT_CB_OK;
}

static struct mgmt_callback image_callback = {
	.callback = on_image_event,
	.event_id = (MGMT_EVT_OP_IMG_MGMT_DFU_CHUNK | MGMT_EVT_OP_IMG_MGMT_DFU_PENDING),
};

int __real_boot_set_next(const struct flash_area *fa, bool active, bool confirm);

int __wrap_boot_set_next(const struct flash_area *fa, bool active, bool confirm)
{
	if (!active && session != SESSION_VERIFIED) {
		if (session == SESSION_UPLOADING || !ask_for_presses()) {
			return -EACCES;
		}
		/* clients time out sooner than the prompt, so let their retry through */
		session = SESSION_VERIFIED;
	}

	return __real_boot_set_next(fa, active, confirm);
}

#ifdef CONFIG_MCUBOOT_BOOTLOADER_MODE_FIRMWARE_UPDATER
static enum mgmt_cb_return on_command(uint32_t event, enum mgmt_cb_return prev_status,
				      int32_t *rc, uint16_t *group, bool *abort_more,
				      void *data, size_t data_size)
{
	const struct mgmt_evt_op_cmd_arg *cmd = data;

	/* would overwrite the firmware loader */
	if (cmd->group == MGMT_GROUP_ID_IMAGE && cmd->op == MGMT_OP_WRITE &&
	    (cmd->id == IMG_MGMT_ID_UPLOAD || cmd->id == IMG_MGMT_ID_ERASE)) {
		LOG_WRN("Images go to the firmware loader, refused");
		*rc = MGMT_ERR_ENOTSUP;
		return MGMT_CB_ERROR_RC;
	}

	return MGMT_CB_OK;
}

static struct mgmt_callback command_callback = {
	.callback = on_command,
	.event_id = MGMT_EVT_OP_CMD_RECV,
};

static enum mgmt_cb_return on_reset(uint32_t event, enum mgmt_cb_return prev_status,
				    int32_t *rc, uint16_t *group, bool *abort_more,
				    void *data, size_t data_size)
{
	const struct os_mgmt_reset_data *reset = data;

	if (reset->boot_mode != BOOT_MODE_TYPE_NORMAL && !ask_for_presses()) {
		*rc = MGMT_ERR_EACCESSDENIED;
		/* keeps Bluetooth on, see update_approval_gate_init() */
		*abort_more = true;
		return MGMT_CB_ERROR_RC;
	}
	update_trial_clear_starts();

	return MGMT_CB_OK;
}

static struct mgmt_callback reset_callback = {
	.callback = on_reset,
	.event_id = MGMT_EVT_OP_OS_MGMT_RESET,
};
#endif

#ifdef CONFIG_MCUBOOT_BOOTLOADER_MODE_FIRMWARE_UPDATER
/*
 * Has to be registered before NCS's os_mgmt_reboot_bt (APPLICATION level),
 * which turns Bluetooth off for every reset request
 */
static int update_approval_gate_init(void)
{
	mgmt_callback_register(&command_callback);
	mgmt_callback_register(&reset_callback);

	return 0;
}

SYS_INIT(update_approval_gate_init, POST_KERNEL, 0);
#endif

static int update_approval_init(void)
{
	mgmt_callback_register(&image_callback);

	return 0;
}

SYS_INIT(update_approval_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
