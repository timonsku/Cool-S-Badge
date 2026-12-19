/*
 * The badge's Bluetooth firmware loader, based on NCS's
 * samples/dfu/fw_loader/ble_mcumgr. MCUboot starts it when the application
 * asks for it or when there is no valid application. On rev1 it always starts
 * first, see field_boot.c.
 *
 * LEDs: breathing blue while waiting, progress in blue, green when complete.
 * Holding a face button restarts the badge, unless an upload is in progress.
 */

#include <zephyr/kernel.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/hci.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/led_strip.h>
#include <zephyr/drivers/regulator.h>
#include <zephyr/mgmt/mcumgr/mgmt/callbacks.h>
#include <zephyr/mgmt/mcumgr/grp/img_mgmt/img_mgmt.h>
#include <zephyr/mgmt/mcumgr/grp/img_mgmt/img_mgmt_callbacks.h>
#include <zephyr/mgmt/mcumgr/transport/smp_bt.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/reboot.h>

#ifdef CONFIG_BOARD_COOL_S_NRF52840_LOADER
#include "field_boot.h"
#endif

#define STRIP_NODE	DT_ALIAS(led_strip)
#define STRIP_LEN	DT_PROP(STRIP_NODE, chain_length)

#define BRIGHTNESS	48
#define FRAME_MS	20
#define BREATHE_MS	3000
#define BREATHE_CONNECTED_MS	1000

/* restart after this long without a connection */
#define IDLE_TIMEOUT_MS	(5 * 60 * MSEC_PER_SEC)
/* ignore presses left over from the approval */
#define BUTTONS_AFTER_MS	2000
/* hold a face button this long to leave */
#define LEAVE_HOLD_MS	3000
/* show the upload as stalled after this long without data */
#define UPLOAD_STALE_MS	5000
/* give up on the upload after this long without data */
#define UPLOAD_ABANDON_MS	(2 * 60 * MSEC_PER_SEC)

#define IMAGE_MAGIC	0x96f3b83d

static const struct device *const strip = DEVICE_DT_GET(STRIP_NODE);
static const struct device *const led_pwr = DEVICE_DT_GET(DT_NODELABEL(led_pwr));
static struct led_rgb pixels[STRIP_LEN];

static const struct gpio_dt_spec buttons[] = {
	GPIO_DT_SPEC_GET(DT_NODELABEL(button0), gpios),
	GPIO_DT_SPEC_GET(DT_NODELABEL(button1), gpios),
	GPIO_DT_SPEC_GET(DT_NODELABEL(button2), gpios),
	GPIO_DT_SPEC_GET(DT_NODELABEL(button3), gpios),
};

static atomic_t connections;
static atomic_t idle_since;	/* uptime in ms when the last connection ended */
static atomic_t upload_total;	/* bytes of the image being uploaded */
static atomic_t upload_done;	/* bytes of it written so far */
static atomic_t upload_at;	/* uptime in ms of the last chunk */
static atomic_t upload_complete;
static atomic_t upload_abandoned;

/*
 * True from the first chunk until the image is complete. A restart would lose
 * the upload with the old application already overwritten.
 */
static bool update_in_progress(void)
{
	return atomic_get(&upload_total) && !atomic_get(&upload_complete);
}

static struct k_work advertise_work;
static uint8_t identity = BT_ID_DEFAULT;

static const struct bt_data ad[] = {
	BT_DATA_BYTES(BT_DATA_FLAGS, (BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR)),
	BT_DATA_BYTES(BT_DATA_UUID128_ALL, SMP_BT_SVC_UUID_VAL),
};

static const struct bt_data sd[] = {
	BT_DATA(BT_DATA_NAME_COMPLETE, CONFIG_BT_DEVICE_NAME, sizeof(CONFIG_BT_DEVICE_NAME) - 1),
};

static void advertise(struct k_work *work)
{
	ARG_UNUSED(work);

	struct bt_le_adv_param param = *BT_LE_ADV_CONN_FAST_1;

	param.id = identity;
	(void)bt_le_adv_start(&param, ad, ARRAY_SIZE(ad), sd, ARRAY_SIZE(sd));
}

static void connected(struct bt_conn *conn, uint8_t err)
{
	ARG_UNUSED(conn);

	if (err) {
		k_work_submit(&advertise_work);
	} else {
		atomic_inc(&connections);
	}
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(reason);

	atomic_dec(&connections);
	atomic_set(&idle_since, (atomic_val_t)k_uptime_get());
}

static void recycled(void)
{
	k_work_submit(&advertise_work);
}

BT_CONN_CB_DEFINE(conn_callbacks) = {
	.connected = connected,
	.disconnected = disconnected,
	.recycled = recycled,
};

static enum mgmt_cb_return on_upload(uint32_t event, enum mgmt_cb_return prev_status,
				     int32_t *rc, uint16_t *group, bool *abort_more,
				     void *data, size_t data_size)
{
	if (event == MGMT_EVT_OP_IMG_MGMT_DFU_CHUNK) {
		const struct img_mgmt_upload_check *check = data;
		const struct img_mgmt_upload_req *req = check->req;

#ifdef CONFIG_BOARD_COOL_S_NRF52840_LOADER
		if (req->off == 0 && !field_boot_accepts(req->img_data.value, req->img_data.len)) {
			*rc = MGMT_ERR_EINVAL;
			return MGMT_CB_ERROR_RC;
		}
#endif
		if (req->off == 0) {
			atomic_set(&upload_total, (atomic_val_t)req->size);
			atomic_clear(&upload_complete);
			atomic_clear(&upload_abandoned);
		}
		atomic_set(&upload_done, (atomic_val_t)(req->off + req->img_data.len));
		atomic_set(&upload_at, (atomic_val_t)k_uptime_get());
	} else if (event == MGMT_EVT_OP_IMG_MGMT_DFU_PENDING) {
#ifdef CONFIG_BOARD_COOL_S_NRF52840_LOADER
		field_boot_confirm();
#endif
		atomic_set(&upload_complete, 1);
	}

	return MGMT_CB_OK;
}

static struct mgmt_callback upload_callback = {
	.callback = on_upload,
	.event_id = MGMT_EVT_OP_IMG_MGMT_DFU_CHUNK | MGMT_EVT_OP_IMG_MGMT_DFU_PENDING,
};

/* Only checks the header, MCUboot does the real validation */
static bool application_present(void)
{
#ifdef CONFIG_BOARD_COOL_S_NRF52840_LOADER
	return field_boot_can_leave();
#else
	const struct flash_area *fa;
	uint32_t magic = 0;

	if (flash_area_open(FIXED_PARTITION_ID(slot0_partition), &fa) != 0) {
		return false;
	}
	(void)flash_area_read(fa, 0, &magic, sizeof(magic));
	flash_area_close(fa);

	return magic == IMAGE_MAGIC;
#endif
}

static void fill(uint8_t r, uint8_t g, uint8_t b, size_t count)
{
	for (size_t i = 0; i < STRIP_LEN; i++) {
		bool on = i < count;

		pixels[i].r = on ? r : 0;
		pixels[i].g = on ? g : 0;
		pixels[i].b = on ? b : 0;
	}
}

/* 0 to 255 and back, once per period */
static uint8_t breathe(int64_t now, uint32_t period)
{
	uint32_t phase = (uint32_t)(now % period) * 512 / period;

	return phase < 256 ? phase : 511 - phase;
}

/* held_ms: how long a face button has been held to leave, 0 if none */
static void draw(int64_t now, int64_t held_ms)
{
	int64_t last_chunk = atomic_get(&upload_at);
	size_t total = atomic_get(&upload_total);

	if (held_ms > 0) {
		size_t lit = (size_t)(held_ms * STRIP_LEN / LEAVE_HOLD_MS) + 1;

		fill(BRIGHTNESS, BRIGHTNESS / 2, 0, MIN(lit, STRIP_LEN));
	} else if (atomic_get(&upload_complete)) {
		fill(0, BRIGHTNESS, 0, STRIP_LEN);
	} else if (update_in_progress()) {
		size_t lit = (size_t)((uint64_t)atomic_get(&upload_done) * STRIP_LEN / total);
		bool stalled = now - last_chunk >= UPLOAD_STALE_MS;
		uint8_t level = stalled ? BRIGHTNESS / 4 + breathe(now, BREATHE_MS) * (BRIGHTNESS * 3 / 4) / 255
					: BRIGHTNESS;

		fill(0, 0, level, MAX(lit, 1));
		/* remaining part, dimmed */
		for (size_t i = lit; i < STRIP_LEN; i++) {
			pixels[i].b = BRIGHTNESS / 12;
		}
	} else {
		uint32_t period = atomic_get(&connections) ? BREATHE_CONNECTED_MS : BREATHE_MS;
		/* never fully dark, so the badge does not look off */
		uint8_t level = BRIGHTNESS / 8 + breathe(now, period) * (BRIGHTNESS - BRIGHTNESS / 8) / 255;

		fill(0, 0, level, STRIP_LEN);
	}

	(void)led_strip_update_rgb(strip, pixels, STRIP_LEN);
}

/* Forgets the upload, so the next one starts from the beginning */
static void abandon_upload(int64_t now)
{
	img_mgmt_reset_upload();
	atomic_set(&upload_abandoned, 1);
	atomic_clear(&upload_total);
	atomic_clear(&upload_done);
	atomic_set(&idle_since, (atomic_val_t)now);
}

static void restart(void)
{
	fill(0, 0, 0, 0);
	(void)led_strip_update_rgb(strip, pixels, STRIP_LEN);
	sys_reboot(SYS_REBOOT_WARM);
}

/* How long a button has been held in ms, 0 if none or while updating */
static int64_t button_held(int64_t now, bool updating)
{
	static int64_t since[ARRAY_SIZE(buttons)];	/* 0 when not counting */
	static bool released[ARRAY_SIZE(buttons)];
	int64_t longest = 0;

	for (size_t i = 0; i < ARRAY_SIZE(buttons); i++) {
		bool down = gpio_pin_get_dt(&buttons[i]) > 0;

		if (!down || updating) {
			released[i] = released[i] || !down;
			since[i] = 0;
			continue;
		}
		if (!since[i] && released[i] && now > BUTTONS_AFTER_MS) {
			since[i] = now;
		}
		if (since[i]) {
			longest = MAX(longest, MAX(now - since[i], 1));
		}
	}

	return longest;
}

/*
 * The badge's address plus one. Windows caches services by address and would
 * not find the loader's under the application's address.
 */
static void use_own_address(void)
{
	bt_addr_le_t addr;
	size_t count = 1;
	int id;

	bt_id_get(&addr, &count);
	if (count < 1 || !BT_ADDR_IS_STATIC(&addr.a)) {
		return;
	}
	addr.a.val[0]++;
	id = bt_id_create(&addr, NULL);
	if (id >= 0) {
		identity = (uint8_t)id;
	}
}

int main(void)
{
#ifdef CONFIG_BOARD_COOL_S_NRF52840_LOADER
	field_boot_init();
#endif
	k_work_init(&advertise_work, advertise);
	mgmt_callback_register(&upload_callback);

	for (size_t i = 0; i < ARRAY_SIZE(buttons); i++) {
		(void)gpio_pin_configure_dt(&buttons[i], GPIO_INPUT);
	}
	if (device_is_ready(led_pwr)) {
		(void)regulator_enable(led_pwr);
	}

	if (bt_enable(NULL) == 0) {
		use_own_address();
		k_work_submit(&advertise_work);
	}

	for (;;) {
#ifdef CONFIG_BOARD_COOL_S_NRF52840_LOADER
		field_boot_alive();
#endif
		int64_t now = k_uptime_get();
		bool updating = update_in_progress();
		int64_t held_ms;

		if (updating && now - atomic_get(&upload_at) > UPLOAD_ABANDON_MS) {
			abandon_upload(now);
			updating = false;
		}
		held_ms = button_held(now, updating);

		if (device_is_ready(strip)) {
			draw(now, held_ms);
		}

		if (!updating && held_ms >= LEAVE_HOLD_MS) {
			restart();
		}
		if (!updating && !atomic_get(&connections) &&
		    now - atomic_get(&idle_since) > IDLE_TIMEOUT_MS &&
		    !atomic_get(&upload_abandoned) && application_present()) {
			restart();
		}

		k_msleep(FRAME_MS);
	}

	return 0;
}
