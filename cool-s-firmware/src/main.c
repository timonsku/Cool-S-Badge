/*
 * Copyright (c) 2018 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include <zephyr/types.h>
#include <stddef.h>
#include <string.h>
#include <errno.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/kernel.h>
#include <zephyr/app_version.h>
#include <zephyr/drivers/gpio.h>
#include <soc.h>
#include <stdlib.h>
#include <math.h>
#include <zephyr/usb/usb_device.h>
#include <zephyr/drivers/regulator.h>
#include <zephyr/retention/bootmode.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/input/input.h>
#include <zephyr/sys/poweroff.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/hci.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/bluetooth/gatt.h>

// #include <bluetooth/services/lbs.h>

#include <zephyr/settings/settings.h>
#include <zephyr/logging/log.h>
#include <dk_buttons_and_leds.h>

#include <zephyr/drivers/led_strip.h>
#include <zephyr/device.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/sys/util.h>

#include <zephyr/device.h>
#include <zephyr/fs/fs.h>
#include <zephyr/fs/littlefs.h>

#include "lodepng.h"
#include "gifdec.h"
#include "update_approval.h"
#include "update_trial.h"
#include "media_files.h"
#include "preview.h"
#include "lua_anim.h"
#include "badge_settings.h"
#include "battery.h"

#ifdef CONFIG_MCUMGR_GRP_STAT
#include <zephyr/mgmt/mcumgr/grp/stat_mgmt/stat_mgmt.h>
#endif

#include <zephyr/mgmt/mcumgr/transport/smp_bt.h>
#include <zephyr/mgmt/mcumgr/mgmt/mgmt_defines.h>
#include <zephyr/mgmt/mcumgr/mgmt/callbacks.h>
#include <zephyr/dfu/mcuboot.h>

gd_GIF *gif;
/* the GIF plays from the preview buffer, not from a file */
static bool gif_is_preview;
/* the file the GIF plays from */
static char gif_path[MEDIA_PATH_MAX];
/*
 * Held by the main loop while it uses gif, and by display_files_lock() while
 * another thread deletes or renames files: the GIF streams from its file.
 */
K_MUTEX_DEFINE(gif_lock);
static bool gif_released;

uint8_t gif_frame[GD_MAX_PIXELS * 3];
uint8_t *gif_color;
int64_t gif_next_frame_at;

#define STORAGE_PARTITION_LABEL	storage_partition
#define STORAGE_PARTITION_ID	FIXED_PARTITION_ID(STORAGE_PARTITION_LABEL)

/* Define an example stats group; approximates seconds since boot. */
STATS_SECT_START(smp_svr_stats)
STATS_SECT_ENTRY(ticks)
STATS_SECT_ENTRY(version_major)
STATS_SECT_ENTRY(version_minor)
STATS_SECT_ENTRY(upload_approval)
STATS_SECT_END;

/* Assign a name to the `ticks` stat. */
STATS_NAME_START(smp_svr_stats)
STATS_NAME(smp_svr_stats, ticks)
STATS_NAME(smp_svr_stats, version_major)
STATS_NAME(smp_svr_stats, version_minor)
STATS_NAME(smp_svr_stats, upload_approval)
STATS_NAME_END(smp_svr_stats);

/* Define an instance of the stats group. */
STATS_SECT_DECL(smp_svr_stats) smp_svr_stats;


FS_LITTLEFS_DECLARE_DEFAULT_CONFIG(cstorage);
static struct fs_mount_t littlefs_mnt = {
	.type = FS_LITTLEFS,
	.fs_data = &cstorage,
	.storage_dev = (void *)STORAGE_PARTITION_ID,
	.mnt_point = "/lfs1"
};

// GIFIMAGE gif;


static struct k_sem sync;

#define NAME_PREFIX_LEN (sizeof(BADGE_NAME_PREFIX) - 1)
/* what is advertised, and LED_BLE_COOL plus the end of the address unless the user named the badge */
static char device_name[NAME_PREFIX_LEN + BADGE_NAME_MAX + 1];
static char default_name[sizeof(device_name)];

const struct device *led_en = DEVICE_DT_GET(DT_NODELABEL(led_pwr));
#define STRIP_NODE		DT_ALIAS(led_strip)
#if DT_NODE_HAS_PROP(DT_ALIAS(led_strip), chain_length)
#define STRIP_NUM_PIXELS	DT_PROP(DT_ALIAS(led_strip), chain_length)
#else
#error Unable to determine length of LED strip
#endif
static struct led_rgb pixels_raw[STRIP_NUM_PIXELS];
static struct led_rgb pixels[STRIP_NUM_PIXELS];

// display state machine: entering a display mode goes through a LOADING_*
// state, where the main loop loads the corresponding file and then
// transitions into the display state
enum display_state {
	DISPLAY_LOADING_STATIC,
	DISPLAY_STATIC,
	DISPLAY_LOADING_GIF,
	DISPLAY_GIF,
	DISPLAY_LOADING_LUA,
	DISPLAY_LUA,
};

/* the kinds of files the badge shows, in the order the bottom buttons step through them */
enum media_kind {
	MEDIA_PNG,
	MEDIA_GIF,
	MEDIA_LUA,
	MEDIA_KINDS,
};

static const struct {
	const char *dir;
	enum display_state loading;
} media_kinds[MEDIA_KINDS] = {
	[MEDIA_PNG] = {"png", DISPLAY_LOADING_STATIC},
	[MEDIA_GIF] = {"gif", DISPLAY_LOADING_GIF},
	[MEDIA_LUA] = {"lua", DISPLAY_LOADING_LUA},
};

/* where pictures and GIFs from the iPixel app go, below the root; they become the default */
#define IPIXEL_PNG "png/ipixel.png"
#define IPIXEL_GIF "gif/ipixel.gif"
/* set from the Bluetooth and input threads, handled in the main loop */
static volatile enum display_state display_state = DISPLAY_LOADING_STATIC;
static bool storage_ok;
static volatile bool bluetooth_ok;
static const struct device *const strip = DEVICE_DT_GET(STRIP_NODE);


struct pixel_animation_frame {
	uint16_t duration_ms;
	struct led_rgb pixels[STRIP_NUM_PIXELS];
};

struct pixel_animation {
	uint16_t num_frames;
	struct pixel_animation_frame *frames;
};

struct pixel_animation current_animation;
bool gifLoaded = false;

LOG_MODULE_REGISTER(app);

// #define DEVICE_NAME             CONFIG_BT_DEVICE_NAME
// #define DEVICE_NAME_LEN         (sizeof(DEVICE_NAME) - 1)


#define RUN_STATUS_LED          DK_LED1
#define CON_STATUS_LED          DK_LED2
#define RUN_LED_BLINK_INTERVAL  1000

#define USER_LED                DK_LED3

#define USER_BUTTON             DK_BTN1_MSK

/*
 * Buttons, as the input thread sees them. Bottom right and bottom left step
 * forwards and backwards through all files: the pictures, then the GIFs,
 * then the Lua scripts. They act on release, and not at all if the press was
 * part of a combination, answered the upload prompt or was held to change the
 * brightness (check_brightness_hold()). Both pressed together twice show the
 * battery (check_battery_double_click()). The top two are the
 * Lua script's, see lua_anim_input(), apart from their combinations.
 */
enum {
	BUTTON_TOP_RIGHT = 0,
	BUTTON_TOP_LEFT = 1,
	BUTTON_BOTTOM_RIGHT = 2,
	BUTTON_BOTTOM_LEFT = 3,
	BUTTON_COUNT = 4,
};
static volatile bool button_held[BUTTON_COUNT];
// a release without a press seen, like a button held through boot, does nothing
static bool button_spent[BUTTON_COUNT] = {true, true, true, true};
static volatile int64_t button_down_at[BUTTON_COUNT];

/* requests from the input and Bluetooth threads, handled by the main loop */
enum {
	REQUEST_RUN_SCRIPT = BIT(7),
	REQUEST_NEXT = BIT(1),
	REQUEST_PREVIOUS = BIT(2),
	REQUEST_SAVE_DRAWING = BIT(3),
	REQUEST_PREVIEW_PLAY = BIT(4),
	REQUEST_PREVIEW_END = BIT(5),
	REQUEST_RENDER = BIT(8),
	REQUEST_SHOW_BATTERY = BIT(9),
	/* show the default file again, or the first one there is */
	REQUEST_RELOAD = BIT(10),
};
static atomic_t requests;

/* the file showing: the n-th in the folder of the current kind, 0 for none */
static volatile int selected;

#define SET_DEFAULT_HOLD_MS 3000
/* both bottom buttons pressed again within this shows the battery */
#define DOUBLE_CLICK_MS 600
/* a bottom button held alone this long changes the brightness instead of the file */
#define BRIGHTNESS_HOLD_MS 500
#define BRIGHTNESS_STEP_MS 100
#define POWER_OFF_HOLD_MS 1000
#define BATTERY_SHOW_MS 3000
/* for the battery voltage to recover once the LEDs are off, before it is read */
#define BATTERY_SETTLE_MS 100
/* while the LEDs show the battery, nothing else is drawn; 0 when they do not */
static volatile int64_t battery_shown_until;
static bool                   notify_enabled;
static struct k_work adv_work;
	
#define BT_UUID_IPIXEL_SRV_VAL BT_UUID_16_ENCODE(0x00fa)
	// BT_UUID_128_ENCODE(0x000000fa, 0x0000, 0x1000, 0x8000, 0x00805f9b34fb)

#define BT_UUID_IPIXEL_WRITE_VAL BT_UUID_16_ENCODE(0xfa02)
	// BT_UUID_128_ENCODE(0x0000fa02, 0x0000, 0x1000, 0x8000, 0x00805f9b34fb)

#define BT_UUID_IPIXEL_NOTIFY_VAL BT_UUID_16_ENCODE(0xfa03)
	// BT_UUID_128_ENCODE(0x0000fa03, 0x0000, 0x1000, 0x8000, 0x00805f9b34fb)

#define BT_UUID_IPIXEL_SRV    BT_UUID_DECLARE_16(0x00fa)
#define BT_UUID_IPIXEL_WRITE    BT_UUID_DECLARE_16(0xfa02)
#define BT_UUID_IPIXEL_NOTIFY    BT_UUID_DECLARE_16(0xfa03)


/* the name's length is set by apply_name() */
static struct bt_data ad[] = {
	BT_DATA_BYTES(BT_DATA_FLAGS, (BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR)),
	BT_DATA(BT_DATA_NAME_COMPLETE, device_name, 0),
};

static const uint8_t led_scan_resp[] = {0x00, 0x72, 0x00, 0x01, 0x05, 0x01};

static const struct bt_data sd[] = {
	BT_DATA(BT_DATA_MANUFACTURER_DATA, led_scan_resp,sizeof(led_scan_resp)),
};

struct __attribute__((packed)) image_header {
	uint16_t length;
	uint16_t data_type;
	uint8_t option;
};

int recovery_timeout = 0;
int shutdown_timeout = 0;

/*
 * Any button but the top left one (button0, MCUboot's) wakes the badge. Waking
 * is a reset, and the top left button held during a reset starts USB recovery.
 */
static const struct gpio_dt_spec wakeup_buttons[] = {
	GPIO_DT_SPEC_GET(DT_NODELABEL(button1), gpios),
	GPIO_DT_SPEC_GET(DT_NODELABEL(button2), gpios),
	GPIO_DT_SPEC_GET(DT_NODELABEL(button3), gpios),
};

#define GAMMA_VAL 2.0
// #define DEVICE_TYPE 0x85 // 64x20
#define DEVICE_TYPE 0x82 // 32x16

void parseCommandPacket(const void *buf, uint16_t len);
void imageCommand(const void *buf, uint16_t len);
int process_gif(const char *path);
void live_draw(uint8_t pixel_index, struct led_rgb color);
struct led_rgb gamma_correction(struct led_rgb color);
struct led_rgb set_brightness(struct led_rgb color, float brightness);
void clear_display();
void display_debug();
void display_warn();
void display_upload_prompt();
static void display_upload_progress(uint32_t permille);
void display_flash_white();
void render();
void check_for_recovery_mode();
void check_power_off();
void check_brightness_hold();
void playback_animation(struct pixel_animation *animation);
void display_state_set(enum display_state state);
void display_state_process();
int save_gif_to_file(const char *filename, const uint8_t* gif_data, size_t gif_size);
static int save_ipixel_png(const void *png, size_t len);
static void make_folder(const char *path);

static ssize_t iPixel_write(struct bt_conn *conn,
			 const struct bt_gatt_attr *attr,
			 const void *buf,
			 uint16_t len, uint16_t offset, uint8_t flags);

static ssize_t read_led(struct bt_conn *conn,
			 const struct bt_gatt_attr *attr,
			 void *buf,
			 uint16_t len, uint16_t offset);

static void lbslc_ccc_cfg_changed(const struct bt_gatt_attr *attr,
				  uint16_t value);

BT_GATT_SERVICE_DEFINE(led_svc,
BT_GATT_PRIMARY_SERVICE(BT_UUID_IPIXEL_SRV),
	BT_GATT_CHARACTERISTIC(BT_UUID_IPIXEL_WRITE,
			       BT_GATT_CHRC_WRITE_WITHOUT_RESP | BT_GATT_CHRC_WRITE,
			       BT_GATT_PERM_WRITE |
			       BT_GATT_PERM_PREPARE_WRITE,
			       NULL, iPixel_write, NULL),
	BT_GATT_CUD("COOL-S", BT_GATT_PERM_READ),
	BT_GATT_CHARACTERISTIC(BT_UUID_IPIXEL_NOTIFY,
			       BT_GATT_CHRC_NOTIFY,
			       BT_GATT_PERM_READ,
			       read_led, NULL, NULL),
	BT_GATT_CCC(lbslc_ccc_cfg_changed,
		    BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),
);


static void lbslc_ccc_cfg_changed(const struct bt_gatt_attr *attr,
				  uint16_t value)
{
	LOG_INF("cfg_change: %u", value);
	notify_enabled = (value == BT_GATT_CCC_NOTIFY);
	if(notify_enabled) {
		LOG_INF("Notifications enabled");
			uint8_t info_notify2[] = {0x00, 0x05, 0x80, 0x0f, 0x15, 0x01, 0x05};
			bt_gatt_notify(NULL, &led_svc.attrs[5], &info_notify2, sizeof(info_notify2));
			// bt_gatt_notify(NULL, &led_svc_ae.attrs[4], &info_notify2, sizeof(info_notify2));

			uint8_t info_notify[11] = {0x0b, 0x00, 0x01, 0x80, DEVICE_TYPE, 0x02, 0x2c, 0x00, 0x00, 0x01, 0x00};
			bt_gatt_notify(NULL, &led_svc.attrs[5], &info_notify, sizeof(info_notify));
			// bt_gatt_notify(NULL, &led_svc_ae.attrs[4], &info_notify, sizeof(info_notify));
		
	}
}


static ssize_t iPixel_write(struct bt_conn *conn,
			 const struct bt_gatt_attr *attr,
			 const void *buf,
			 uint16_t len, uint16_t offset, uint8_t flags)
{
	// LOG_INF("LED attribute write, handle: %u, conn: %p", attr->handle, (void *)conn);

	LOG_INF("\nNew packet of length: %u", len);
	
	if(len < 70){
		LOG_HEXDUMP_INF(buf, len, "data:");
	}
	LOG_INF("Offset: %u", offset);
	LOG_INF("Flags: %u", flags);

	if(len >= 4){
		if(((uint8_t *)buf)[3] == 0x80) {
			LOG_INF("Command packet received");
			parseCommandPacket(buf, len);
		} else {
			LOG_INF("Data packet received");
			imageCommand(buf, len);
		}
	}else {
		LOG_ERR("Write led: Incorrect data length: %u", len);
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
	}

	return len;
}


void parseCommandPacket(const void *buf, uint16_t len)
{
	LOG_INF("Parsing command packet...");
	const uint8_t *data = (const uint8_t *)buf;
	uint8_t commandType = data[0];
	switch(commandType) {
		case 0x08:
			LOG_INF("Device Info Request received");
			uint8_t info_notify[11] = {0x0b, 0x00, 0x01, 0x80, DEVICE_TYPE, 0x02, 0x2c, 0x00, 0x00, 0x01, 0x00};
			bt_gatt_notify(NULL, &led_svc.attrs[5], &info_notify, sizeof(info_notify));
			break;
		case 0x07:
			LOG_INF("Image ack request received");
			unsigned char bytes[] = {0x5, 0x0, 0x8, 0x80, 0x1};
			bt_gatt_notify(NULL, &led_svc.attrs[5], &bytes, sizeof(bytes));
			unsigned char bytes2[] = {0x5, 0x0, 0x11, 0x0, 0x3};
			bt_gatt_notify(NULL, &led_svc.attrs[5], &bytes2, sizeof(bytes2));
			break;
		case 0x05:
			if(data[2] == 0x04) {
				LOG_INF("Brightness adjustment packet received: %u", data[4]);
				badge_settings_set_brightness(MIN(data[4], 100));
			}
			break;
		case 0x04:
			if(data[2] == 0x03) {
				LOG_INF("Clear display command received");
				// clear display
				clear_display();
			}
			break;
		default:
			LOG_WRN("Unknown command type: %#02x", commandType);
			break;
	}
}

void imageCommand(const void *buf, uint16_t len)
{
	LOG_INF("Parsing image command packet...");
	uint8_t *data = (const uint8_t *)buf;
	
	if(len <= 10){
		uint8_t commandType = data[0];
		switch(commandType) {
		case 0x05:
			if(data[2] == 0x04 && data[3] == 0x01) {
				if(data[4] == 0x01){
					LOG_INF("Live draw start packet received");
					clear_display();
					// live drawing renders directly, no file load needed
					selected = 0;
					display_state_set(DISPLAY_STATIC);
				} else if(data[4] == 0x00){
					LOG_INF("Live draw stop packet received");
					// respond with ack by sending packet back
					data[3] = 0x01;
					bt_gatt_notify(NULL, &led_svc.attrs[5], data, len);
					// saved by the main loop, which also loads the default files
					selected = 0;
					atomic_or(&requests, REQUEST_SAVE_DRAWING);
				}
			} else {
				LOG_WRN("Unknown Draw Command Packet received");
			}
			break;
		case 0x0a:
			LOG_INF("Live draw pixel data packet received");
			// live drawing renders directly, no file load needed
			display_state_set(DISPLAY_STATIC);
			if(len > 10){
				LOG_ERR("Invalid live draw pixel data packet length: %u", len);
				break;
			}
			if(data[9] != 0x00) {
				break;
			}
			uint8_t pixel_index = data[8];
			struct led_rgb color;
			color.r = data[5];
			color.g = data[6];
			color.b = data[7];
			live_draw(pixel_index, color);
			break;
		default:
			LOG_WRN("Unknown image command type: %#02x", commandType);
			break;
		}
	}else{
		LOG_INF("Bitmap data packet received, length: %u", len);
		/* 15 byte header plus the file signature. Shorter would wrap len - 15. */
		if(len < 15 + 4){
			LOG_WRN("Bitmap data packet too short");
			return;
		}
		struct image_header img_header;
		memcpy(&img_header, &data[0], sizeof(img_header));
		LOG_INF("Image length: %u, data type: %#04x, option: %#02x", img_header.length, img_header.data_type, img_header.option);

		// GIF
		if(img_header.data_type == 0x03 && data[15] == 0x47 && data[16] == 0x49 && data[17] == 0x46){
			LOG_INF("GIF header detected");
			// acknowledge receipt
			unsigned char bytes[] = {0x5, 0x0, 0x8, 0x80, 0x1};
			bt_gatt_notify(NULL, &led_svc.attrs[5], &bytes, sizeof(bytes));
			unsigned char bytes2[] = {0x5, 0x0, 0x3, 0x0, 0x3};
			bt_gatt_notify(NULL, &led_svc.attrs[5], &bytes2, sizeof(bytes2));

			// LOG_HEXDUMP_DBG(data,len,"Raw GIF packet");
			if (save_gif_to_file(MEDIA_ROOT "/" IPIXEL_GIF, &data[15], len - 15) == 0) {
				// the app expects its GIF to be the default from now on
				badge_settings_set_default(IPIXEL_GIF, sizeof(IPIXEL_GIF) - 1);
				// only the main loop may open or close the decoder it is playing from
				atomic_or(&requests, REQUEST_RELOAD);
			}
		}
		
		// PNG
		if(data[15] == 0x89 && data[16] == 0x50 && data[17] == 0x4e && data[18] == 0x47){
			LOG_INF("PNG header detected");
			if (png_to_pixels(&data[15], len - 15, pixels_raw, STRIP_NUM_PIXELS) == 0) {
				render();
				display_state_set(DISPLAY_STATIC);
				// kept as sent, the badge decodes it again at boot
				if (save_ipixel_png(&data[15], len - 15) == 0) {
					atomic_or(&requests, REQUEST_RELOAD);
				}
			}
			// acknowledge receipt
			unsigned char bytes[] = {0x5, 0x0, 0x8, 0x80, 0x1};
			bt_gatt_notify(NULL, &led_svc.attrs[5], &bytes, sizeof(bytes));
			unsigned char bytes2[] = {0x5, 0x0, 0x3, 0x0, 0x3};
			bt_gatt_notify(NULL, &led_svc.attrs[5], &bytes2, sizeof(bytes2));
		}
	}
	
}


void live_draw(uint8_t pixel_index, struct led_rgb color)
{

	if(pixel_index < STRIP_NUM_PIXELS){
		pixels_raw[pixel_index] = color;
		render();
	} else {
		LOG_ERR("live_draw: Pixel index out of bounds: %u", pixel_index);
	}
}

void clear_display()
{
	LOG_INF("Clearing display");
	memset(&pixels_raw, 0x00, sizeof(pixels_raw));
	render();
}

struct led_rgb gamma_correction(struct led_rgb color) {
	color.r = (uint8_t)(pow(color.r / 255.0, GAMMA_VAL) * 255);
	color.g = (uint8_t)(pow(color.g / 255.0, GAMMA_VAL) * 255);
	color.b = (uint8_t)(pow(color.b / 255.0, GAMMA_VAL) * 255);
	return color;
}

struct led_rgb set_brightness(struct led_rgb color, float brightness) {
	color.r = (uint8_t)(color.r * brightness);
	color.g = (uint8_t)(color.g * brightness);
	color.b = (uint8_t)(color.b * brightness);
	return color;
}

void render(){
	// nothing may paint over, or imitate, the upload prompt
	if(update_approval_waiting()){
		return;
	}
	// drawn again once the battery gauge is gone
	if(battery_shown_until){
		return;
	}
	// check if if all black and turn off power if so
	for(int i = 0; i < STRIP_NUM_PIXELS; i++) {
		if(pixels_raw[i].r != 0 || pixels_raw[i].g != 0 || pixels_raw[i].b != 0) {
			goto draw;
		}
	}
	LOG_INF("All pixels black, turning off power to LED strip");
	regulator_disable(led_en);
	return;

	draw:
	if(!regulator_is_enabled(led_en)) {
		regulator_enable(led_en);
		k_sleep(K_MSEC(2));
	}
	float brightness = badge_settings_brightness() / 100.0f;
	for(int i = 0; i < STRIP_NUM_PIXELS; i++) {
		pixels[i] = set_brightness(pixels_raw[i], brightness);
		pixels[i] = gamma_correction(pixels[i]);
	}
	int rc = led_strip_update_rgb(strip, pixels, STRIP_NUM_PIXELS);
	if (rc) {
		LOG_ERR("couldn't update strip: %d", rc);
	}
}

// on the main loop, which is the one that renders
void display_brightness_changed(void) {
	atomic_or(&requests, REQUEST_RENDER);
}

// used from the next time the badge advertises, which is after a disconnect
static void apply_name(void) {
	struct badge_settings s;
	badge_settings_get(&s);
	if (s.name[0]) {
		snprintk(device_name, sizeof(device_name), BADGE_NAME_PREFIX "%s", s.name);
	} else {
		strcpy(device_name, default_name);
	}
	ad[1].data_len = strlen(device_name);
	bt_set_name(device_name);
	// only succeeds while advertising
	(void)bt_le_adv_update_data(ad, ARRAY_SIZE(ad), sd, ARRAY_SIZE(sd));
	LOG_INF("Device name: %s", device_name);
}

void bluetooth_name_changed(void) {
	apply_name();
}

void bluetooth_default_name(char *out, size_t len) {
	strncpy(out, &default_name[NAME_PREFIX_LEN], len - 1);
	out[len - 1] = '\0';
}




// keeps the GIF that is playing if the new one does not open
int process_gif(const char *path) {
	LOG_INF("Opening GIF %s", path);
	k_mutex_lock(&gif_lock, K_FOREVER);
	gd_GIF *next = gd_open_gif(path);
	if(!next){
		k_mutex_unlock(&gif_lock);
		LOG_ERR("GIF open error");
		return -EINVAL;
	}
	if(gif){
		gd_close_gif(gif);
	}
	gif = next;
	gif_is_preview = false;
	strncpy(gif_path, path, sizeof(gif_path) - 1);
	k_mutex_unlock(&gif_lock);
	return 0;
}

// a path at or below the folder or file dir
static bool path_within(const char *path, const char *dir) {
	size_t len = strlen(dir);
	return strncmp(path, dir, len) == 0 && (path[len] == '\0' || path[len] == '/');
}

void display_files_lock(const char *path) {
	k_mutex_lock(&gif_lock, K_FOREVER);
	if (gif && !gif_is_preview && path_within(gif_path, path)) {
		LOG_INF("Closing %s, it is about to change", gif_path);
		gd_close_gif(gif);
		gif = NULL;
		gif_released = true;
	}
}

void display_files_unlock(void) {
	bool reload = gif_released;
	gif_released = false;
	k_mutex_unlock(&gif_lock);
	if (reload) {
		atomic_or(&requests, REQUEST_RELOAD);
	}
}

void display_preview_play(void) {
	atomic_or(&requests, REQUEST_PREVIEW_PLAY);
}

void display_preview_end(void) {
	atomic_or(&requests, REQUEST_PREVIEW_END);
}

/* the file in the lua folder to run, for REQUEST_RUN_SCRIPT */
static atomic_t script_requested;

int display_run_script(const char *name) {
	char path[MEDIA_PATH_MAX];
	int count = media_count("lua");
	for (int i = 1; i <= count; i++) {
		if (media_path("lua", i, path, sizeof(path)) == 0 &&
		    strcmp(strrchr(path, '/') + 1, name) == 0) {
			atomic_set(&script_requested, i);
			atomic_or(&requests, REQUEST_RUN_SCRIPT);
			return 0;
		}
	}
	return -ENOENT;
}

// plays the GIF in the preview buffer, see preview.h
static void play_preview(void) {
	size_t len;
	const uint8_t *data = preview_data(&len);
	if (preview_receiving() || len == 0) {
		return;
	}
	gd_GIF *next = gd_open_gif_memory(data, len);
	if (!next) {
		LOG_WRN("The preview is not a GIF the badge can play");
		return;
	}
	k_mutex_lock(&gif_lock, K_FOREVER);
	if (gif) {
		gd_close_gif(gif);
	}
	gif = next;
	gif_is_preview = true;
	k_mutex_unlock(&gif_lock);
	gif_next_frame_at = 0;
	display_state = DISPLAY_GIF;
}

// the last frame stays up; the buttons go back to the files
static void end_preview(void) {
	if (gif_is_preview && display_state == DISPLAY_GIF) {
		display_state = DISPLAY_STATIC;
	}
}

static void play_gif_frame(void) {
	int ret;
	if(!gif || display_state != DISPLAY_GIF || k_uptime_get() < gif_next_frame_at){
		return;
	}
	// a new preview is being written over this one
	if(gif_is_preview && preview_receiving()){
		return;
	}
	ret = gd_get_frame(gif);
	if (ret == -1){return;}
	if (ret == 0){
		// reached the GIF end: loop back to the first frame
		gd_rewind(gif);
		ret = gd_get_frame(gif);
		if (ret <= 0){return;}
	}
	gd_render_frame(gif, gif_frame);
	// only the first row of the frame is displayed on the LED strip;
	// for GIFs with a global color table, pixels matching the background
	// color are blanked (bgindex is meaningless without a GCT)
	uint8_t *bgcolor = gif->gct.size ? &gif->gct.colors[gif->bgindex * 3] : NULL;
	for (int j = 0; j < gif->width && j < STRIP_NUM_PIXELS; j++) {
		uint8_t *px = &gif_frame[j * 3];
		if (bgcolor && !memcmp(bgcolor, px, 3)) {
			pixels_raw[j].r = 0;
			pixels_raw[j].g = 0;
			pixels_raw[j].b = 0;
		} else {
			pixels_raw[j].r = px[0];
			pixels_raw[j].g = px[1];
			pixels_raw[j].b = px[2];
		}
	}
	render();
	// GIF delay is in centiseconds. Don't sleep through it: it can be 11 minutes,
	// and the main loop also runs the buttons and the upload prompt.
	gif_next_frame_at = k_uptime_get() + gif->gce.delay * 10;
}

void playback_animation(struct pixel_animation *animation) {
	k_mutex_lock(&gif_lock, K_FOREVER);
	play_gif_frame();
	k_mutex_unlock(&gif_lock);
}

void display_state_set(enum display_state state) {
	display_state = state;
}

static enum media_kind current_kind(void) {
	switch (display_state) {
	case DISPLAY_LOADING_GIF:
	case DISPLAY_GIF:
		return MEDIA_GIF;
	case DISPLAY_LOADING_LUA:
	case DISPLAY_LUA:
		return MEDIA_LUA;
	default:
		return MEDIA_PNG;
	}
}

static bool file_exists(const char *path) {
	struct fs_dirent info;
	return fs_stat(path, &info) == 0 && info.type == FS_DIR_ENTRY_FILE;
}

static void show_file(enum media_kind kind, int index) {
	selected = index;
	display_state_set(media_kinds[kind].loading);
}

/*
 * The default file the settings name, or else the first file there is, in
 * the order of the bottom buttons. Only files in the media folders count.
 */
static void show_start(void) {
	char set[BADGE_PATH_MAX + 1];
	char path[MEDIA_PATH_MAX];

	badge_settings_default(set, sizeof(set));
	if (set[0]) {
		snprintf(path, sizeof(path), MEDIA_ROOT "/%s", set);
		for (int kind = 0; kind < MEDIA_KINDS; kind++) {
			int index = media_index(media_kinds[kind].dir, path);
			if (index > 0) {
				show_file(kind, index);
				return;
			}
		}
		LOG_WRN("The default file %s is not in a media folder", path);
	}
	for (int kind = 0; kind < MEDIA_KINDS; kind++) {
		if (media_count(media_kinds[kind].dir) > 0) {
			show_file(kind, 1);
			return;
		}
	}
	LOG_INF("Nothing to show");
	selected = 0;
	display_state_set(DISPLAY_STATIC);
	clear_display();
}

static int run_script(const char *path) {
	if (!file_exists(path)) {
		return -ENOENT;
	}
	return lua_anim_start(path);
}

static int show_static(const char *path) {
	LOG_INF("Showing %s", path);
	int rc = png_file_to_pixels(path, pixels_raw, STRIP_NUM_PIXELS);
	if (rc == 0) {
		render();
	}
	return rc;
}

/* A file that does not load leaves what was showing: a GIF keeps playing, a script shows its error. */
void display_state_process() {
	char path[MEDIA_PATH_MAX];
	enum media_kind kind = current_kind();
	int rc;

	switch (display_state) {
	case DISPLAY_LOADING_STATIC:
		// change state first, so that a request arriving while loading is not lost
		display_state = DISPLAY_STATIC;
		rc = media_path(media_kinds[kind].dir, selected, path, sizeof(path));
		if (rc == 0) {
			rc = show_static(path);
		}
		break;
	case DISPLAY_LOADING_GIF:
		// until it plays: another thread may be about to delete the file
		k_mutex_lock(&gif_lock, K_FOREVER);
		display_state = DISPLAY_GIF;
		rc = media_path(media_kinds[kind].dir, selected, path, sizeof(path));
		if (rc == 0) {
			rc = process_gif(path);
		}
		if (rc == 0) {
			gd_rewind(gif);
			gif_next_frame_at = 0;
		}
		k_mutex_unlock(&gif_lock);
		break;
	case DISPLAY_LOADING_LUA:
		display_state = DISPLAY_LUA;
		rc = media_path(media_kinds[kind].dir, selected, path, sizeof(path));
		if (rc == 0) {
			rc = run_script(path);
		}
		break;
	default:
		return;
	}
	if (rc != 0) {
		LOG_WRN("Cannot show %s file %d: %d", media_kinds[kind].dir, selected, rc);
	}
}

// the next or previous file: the pictures, then the GIFs, then the scripts, round and round
static void step_file(int delta) {
	enum media_kind kind = current_kind();
	int counts[MEDIA_KINDS];
	int total = 0;

	for (int k = 0; k < MEDIA_KINDS; k++) {
		counts[k] = MAX(media_count(media_kinds[k].dir), 0);
		total += counts[k];
	}
	// files may have been removed since; 0 is before the first
	int index = CLAMP(selected, 0, counts[kind]);
	if (total == 0 || (total == 1 && index > 0)) {
		LOG_INF("Nothing else to show");
		return;
	}
	index += delta;
	while (index < 1 || index > counts[kind]) {
		if (index < 1) {
			kind = (kind + MEDIA_KINDS - 1) % MEDIA_KINDS;
			index = counts[kind];
		} else {
			kind = (kind + 1) % MEDIA_KINDS;
			index = 1;
		}
	}
	LOG_INF("Selecting %s file %d of %d", media_kinds[kind].dir, index, counts[kind]);
	show_file(kind, index);
}

static void set_selection_as_default(void) {
	char path[MEDIA_PATH_MAX];

	if (selected < 1 || media_path(media_kinds[current_kind()].dir, selected, path, sizeof(path)) != 0) {
		return;
	}
	// the settings name it, the file stays where it is
	const char *relative = &path[sizeof(MEDIA_ROOT "/") - 1];
	int rc = badge_settings_set_default(relative, strlen(relative));
	if (rc != 0) {
		LOG_ERR("Could not make %s the default: %d", path, rc);
		return;
	}
	LOG_INF("%s is the new default", path);
	display_flash_white();
}

static ssize_t read_led(struct bt_conn *conn,
			  const struct bt_gatt_attr *attr,
			  void *buf,
			  uint16_t len,
			  uint16_t offset)
{
	const char *value = attr->user_data;

	LOG_INF("Attribute read, handle: %u, conn: %p", attr->handle,
		(void *)conn);

	return 0;
}

static void adv_work_handler(struct k_work *work)
{
	int err = bt_le_adv_start(BT_LE_ADV_CONN_FAST_2, ad, ARRAY_SIZE(ad), sd, ARRAY_SIZE(sd));

	if (err) {
		LOG_INF("Advertising failed to start (err %d)\n", err);
		return;
	}

	bluetooth_ok = true;
	LOG_INF("Advertising successfully started\n");
}

static void advertising_start(void)
{
	k_work_submit(&adv_work);
}

static void connected(struct bt_conn *conn, uint8_t err)
{
	if (err) {
		LOG_INF("Connection failed, err 0x%02x %s\n", err, bt_hci_err_to_str(err));
		return;
	}
	bluetooth_ok = true;
	LOG_INF("Connected\n");
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	LOG_INF("Disconnected, reason 0x%02x %s\n", reason, bt_hci_err_to_str(reason));
}

static void le_param_updated(struct bt_conn *conn, uint16_t interval, uint16_t latency, uint16_t timeout)
{
	LOG_INF("Connection parameters: interval %u.%02u ms, latency %u, timeout %u ms",
		interval * 5 / 4, (interval * 125) % 100, latency, timeout * 10);
}

static void att_mtu_updated(struct bt_conn *conn, uint16_t tx, uint16_t rx)
{
	LOG_INF("ATT MTU: tx %u, rx %u", tx, rx);
}

static struct bt_gatt_cb gatt_callbacks = {
	.att_mtu_updated = att_mtu_updated,
};

// Shows that SMP requests reach the badge. Only the OS group, which every tool starts with,
// so file and image uploads do not flood the log.
static enum mgmt_cb_return on_smp_command(uint32_t event, enum mgmt_cb_return prev_status,
					  int32_t *rc, uint16_t *group, bool *abort_more,
					  void *data, size_t data_size)
{
	const struct mgmt_evt_op_cmd_arg *cmd = data;

	if (cmd->group == MGMT_GROUP_ID_OS) {
		LOG_INF("SMP request: group %u, id %u, op %u", cmd->group, cmd->id, cmd->op);
	}
	return MGMT_CB_OK;
}

static struct mgmt_callback smp_command_callback = {
	.callback = on_smp_command,
	.event_id = MGMT_EVT_OP_CMD_RECV,
};

static void recycled_cb(void)
{
	LOG_INF("Connection object available from previous conn. Disconnect is complete!\n");
	advertising_start();
}


BT_CONN_CB_DEFINE(conn_callbacks) = {
	.connected        = connected,
	.disconnected     = disconnected,
	.recycled         = recycled_cb,
	.le_param_updated = le_param_updated,
#ifdef CONFIG_BT_LBS_SECURITY_ENABLED
	.security_changed = security_changed,
#endif
};


static int button_index(uint16_t code)
{
	switch(code) {
		case INPUT_KEY_0: return 0;
		case INPUT_KEY_1: return 1;
		case INPUT_KEY_2: return 2;
		case INPUT_KEY_3: return 3;
		default: return -1;
	}
}

// Both top buttons pressed, then let go before they would turn the badge off.
// Called before button_held changes.
static void check_battery_combo(int index, bool pressed, bool consumed)
{
	static int64_t since;
	bool top = index == BUTTON_TOP_RIGHT || index == BUTTON_TOP_LEFT;
	int other = index == BUTTON_TOP_RIGHT ? BUTTON_TOP_LEFT : BUTTON_TOP_RIGHT;

	if (consumed) {
		since = 0;
	} else if (pressed) {
		// a bottom button as well makes it another combination
		bool alone = !button_held[BUTTON_BOTTOM_RIGHT] && !button_held[BUTTON_BOTTOM_LEFT];
		since = top && alone && button_held[other] ? k_uptime_get() : 0;
	} else if (since && top) {
		if (k_uptime_get() - since < POWER_OFF_HOLD_MS) {
			atomic_or(&requests, REQUEST_SHOW_BATTERY);
		}
		since = 0;
	}
}

// Both bottom buttons pressed together twice in quick succession, like a double click.
static void check_battery_double_click(int index, bool pressed, bool consumed)
{
	static int64_t first;
	bool bottom = index == BUTTON_BOTTOM_RIGHT || index == BUTTON_BOTTOM_LEFT;
	int other = index == BUTTON_BOTTOM_RIGHT ? BUTTON_BOTTOM_LEFT : BUTTON_BOTTOM_RIGHT;

	if (consumed) {
		first = 0;
		return;
	}
	if (!pressed || !bottom || !button_held[other] ||
	    button_held[BUTTON_TOP_RIGHT] || button_held[BUTTON_TOP_LEFT]) {
		return;
	}
	// the second of the two went down: one click of the pair
	int64_t now = k_uptime_get();
	if (first && now - first < DOUBLE_CLICK_MS) {
		atomic_or(&requests, REQUEST_SHOW_BATTERY);
		first = 0;
	} else {
		first = now;
	}
}

static void input_event_callback(struct input_event *evt, void *user_data)
{
	int index = button_index(evt->code);
	if (index < 0) {
		LOG_WRN("Unknown button event code: %u", evt->code);
		goto sync;
	}
	// presses that answer the upload prompt must not also act on the display
	bool consumed = update_approval_button(index, evt->value);
	check_battery_combo(index, evt->value, consumed);
	check_battery_double_click(index, evt->value, consumed);
	if (evt->value) {
		button_down_at[index] = k_uptime_get();
	}
	LOG_INF("Button %d %s", index, evt->value ? "pressed" : "released");
	// the script sees every press and release of the top buttons, as they happen
	if (!consumed && (index == BUTTON_TOP_LEFT || index == BUTTON_TOP_RIGHT)) {
		lua_anim_input(index == BUTTON_TOP_LEFT ? LUA_BUTTON_LEFT : LUA_BUTTON_RIGHT, evt->value);
	}

	if (evt->value) {
		button_spent[index] = consumed;
		// a combination is not also a single press
		for (int i = 0; i < BUTTON_COUNT; i++) {
			if (i != index && button_held[i]) {
				button_spent[i] = true;
				button_spent[index] = true;
			}
		}
		button_held[index] = true;
	} else {
		button_held[index] = false;
		if (!button_spent[index] && !consumed) {
			switch (index) {
			case BUTTON_BOTTOM_RIGHT:
				atomic_or(&requests, REQUEST_NEXT);
				break;
			case BUTTON_BOTTOM_LEFT:
				atomic_or(&requests, REQUEST_PREVIOUS);
				break;
			}
		}
		button_spent[index] = true;
	}

sync:
	
	if (evt->sync) {
		LOG_INF("Input event sync");
		k_sem_give(&sync);
	}
}

INPUT_CALLBACK_DEFINE(NULL, input_event_callback, NULL);


void display_debug()
{
	// all white
	for(int i = 0; i < STRIP_NUM_PIXELS; i++) {
		pixels_raw[i] = (struct led_rgb){.r = 255, .g = 255, .b = 255};
	}
	render();
}

void display_upload_prompt()
{
	const uint32_t period_ms = 2000;
	const uint32_t min_level = 3;
	const uint32_t max_level = 48;
	uint32_t t = k_uptime_get_32() % period_ms;
	uint32_t ramp = (t < period_ms / 2) ? t : period_ms - t; // 0..1000
	uint32_t level = min_level + (max_level - min_level) * (ramp * ramp / 1000) / 1000;

	if(!regulator_is_enabled(led_en)) {
		regulator_enable(led_en);
		k_sleep(K_USEC(500));
	}
	for(int i = 0; i < STRIP_NUM_PIXELS; i++) {
		pixels[i] = (struct led_rgb){.r = level, .g = level * 2 / 3, .b = 0};
	}
	int rc = led_strip_update_rgb(strip, pixels, STRIP_NUM_PIXELS);
	if (rc) {
		LOG_ERR("couldn't update strip: %d", rc);
	}
}

// How much of a firmware upload arrived, LEDs along the chain lit blue, the next one pulsing.
// Fixed levels like the prompt, as the brightness can be zero.
static void display_upload_progress(uint32_t permille)
{
	const uint32_t period_ms = 1000;
	uint32_t t = k_uptime_get_32() % period_ms;
	uint32_t ramp = (t < period_ms / 2) ? t : period_ms - t; // 0..500
	int lit = (int)(permille * STRIP_NUM_PIXELS / 1000);

	if(!regulator_is_enabled(led_en)) {
		regulator_enable(led_en);
		k_sleep(K_USEC(500));
	}
	for(int i = 0; i < STRIP_NUM_PIXELS; i++) {
		if(i < lit) {
			pixels[i] = (struct led_rgb){.r = 0, .g = 24, .b = 64};
		}else if(i == lit) {
			uint8_t level = 4 + 60 * ramp / 500;
			pixels[i] = (struct led_rgb){.r = 0, .g = level * 3 / 8, .b = level};
		}else{
			pixels[i] = (struct led_rgb){.r = 0, .g = 0, .b = 2};
		}
	}
	int rc = led_strip_update_rgb(strip, pixels, STRIP_NUM_PIXELS);
	if (rc) {
		LOG_ERR("couldn't update strip: %d", rc);
	}
}

// LEDs along the chain for the charge, green from 60 %, yellow from 30 %, red below.
// All blue on USB power, where there is no reading. Fixed level, as the brightness can be zero.
static void display_battery(void)
{
	struct battery_state battery;
	struct led_rgb color = {.r = 0, .g = 0, .b = 64};
	int lit = STRIP_NUM_PIXELS;

	// measured with the LEDs off, as their current pulls the voltage down
	if(regulator_is_enabled(led_en)) {
		regulator_disable(led_en);
	}
	k_sleep(K_MSEC(BATTERY_SETTLE_MS));
	battery_update(true);
	battery_get(&battery);
	if (!battery.usb && battery.valid) {
		// a full chain from 95 %, as a charged battery soon reads a little below 100 %
		lit = battery.percent >= 95 ? STRIP_NUM_PIXELS :
		      MAX(1, DIV_ROUND_UP(battery.percent * (STRIP_NUM_PIXELS - 1), 95));
		if (battery.percent >= 60) {
			color = (struct led_rgb){.r = 0, .g = 96, .b = 0};
		} else if (battery.percent >= 30) {
			color = (struct led_rgb){.r = 96, .g = 72, .b = 0};
		} else {
			color = (struct led_rgb){.r = 96, .g = 0, .b = 0};
		}
		LOG_INF("Battery %u mV, %u%%", battery.mv, battery.percent);
	} else {
		LOG_INF("On USB power, no battery reading");
	}

	if(!regulator_is_enabled(led_en)) {
		regulator_enable(led_en);
		k_sleep(K_MSEC(100));
	}
	for(int i = 0; i < STRIP_NUM_PIXELS; i++) {
		pixels[i] = i < lit ? color : (struct led_rgb){0};
	}
	led_strip_update_rgb(strip, pixels, STRIP_NUM_PIXELS);
	battery_shown_until = k_uptime_get() + BATTERY_SHOW_MS;
}

void display_flash_white()
{
	// confirms a button action
	if(!regulator_is_enabled(led_en)) {
		regulator_enable(led_en);
		k_sleep(K_USEC(500));
	}
	for(int i = 0; i < STRIP_NUM_PIXELS; i++) {
		pixels[i] = (struct led_rgb){.r = 96, .g = 96, .b = 96};
	}
	led_strip_update_rgb(strip, pixels, STRIP_NUM_PIXELS);
	k_sleep(K_MSEC(200));
	render();
}

void display_warn()
{
	// all red
	for(int i = 0; i < STRIP_NUM_PIXELS; i++) {
		pixels_raw[i] = (struct led_rgb){.r = 255, .g = 0, .b = 0};
	}
	render();
	k_sleep(K_MSEC(250));
	for(int i = 0; i < STRIP_NUM_PIXELS; i++) {
		pixels_raw[i] = (struct led_rgb){.r = 0, .g = 0, .b = 255};
	}
	render();
	k_sleep(K_MSEC(250));
}

void check_for_recovery_mode()
{
	if(recovery_timeout != 0 && k_uptime_get() > recovery_timeout) {
		LOG_INF("Rebooting into MCUboot serial recovery mode now...");
		recovery_timeout = 0;
		lua_anim_stop();
		badge_settings_flush();
		int rc = fs_unmount(&littlefs_mnt);
		if (rc < 0) {
			LOG_ERR("Error unmounting littlefs [%d]", rc);
		}
		k_yield();
		sys_reboot(SYS_REBOOT_WARM);
	}
	if(button_held[BUTTON_TOP_RIGHT] && button_held[BUTTON_TOP_LEFT] &&
	   button_held[BUTTON_BOTTOM_RIGHT] && button_held[BUTTON_BOTTOM_LEFT]){
		if(recovery_timeout == 0){
			recovery_timeout = k_uptime_get() + 10000;
		}
		display_warn();
		LOG_INF("All buttons pressed, entering MCUboot serial recovery in %d seconds...", (int)((recovery_timeout - k_uptime_get()) / 1000));
	}else{
		if(recovery_timeout != 0){
			LOG_INF("Button combo released, cancelling MCUboot serial recovery.");
		}
		recovery_timeout = 0;
	}
}

// makes the folder for a file below MEDIA_ROOT if it is not there yet
static void make_folder(const char *path)
{
	char folder[MEDIA_PATH_MAX];
	const char *slash = strrchr(path, '/');

	snprintf(folder, sizeof(folder), "%.*s", (int)(slash - path), path);
	int rc = fs_mkdir(folder);
	if (rc < 0 && rc != -EEXIST) {
		LOG_ERR("Could not make %s: %d", folder, rc);
	}
}

// a picture from the iPixel app, or a drawing in it, as a PNG file; it becomes the default
static int save_ipixel_png(const void *png, size_t len)
{
	make_folder(MEDIA_ROOT "/" IPIXEL_PNG);
	int rc = file_write_replace(MEDIA_ROOT "/" IPIXEL_PNG, MEDIA_ROOT "/.ipixel.tmp", png, len);
	if (rc == 0) {
		badge_settings_set_default(IPIXEL_PNG, sizeof(IPIXEL_PNG) - 1);
	}
	return rc;
}

int save_gif_to_file(const char *filename, const uint8_t* gif_data, size_t gif_size)
{
	make_folder(filename);
	// it may be the GIF that is playing
	display_files_lock(filename);
	int rc = file_write_replace(filename, MEDIA_ROOT "/.ipixel.tmp", gif_data, gif_size);
	display_files_unlock();
	if (rc == 0) {
		LOG_INF("Saved GIF data to file %s", filename);
	}
	return rc;
}

static void power_off_now(void)
{
	LOG_INF("Shutting down now...");
	for (int i = 0; i < ARRAY_SIZE(wakeup_buttons); i++) {
		int rc = gpio_pin_configure_dt(&wakeup_buttons[i], GPIO_INPUT);
		if (rc == 0) {
			rc = gpio_pin_interrupt_configure_dt(&wakeup_buttons[i], GPIO_INT_LEVEL_ACTIVE);
		}
		if (rc < 0) {
			LOG_ERR("Could not configure wakeup button %d (%d)", i, rc);
		}
	}
	lua_anim_stop();
	badge_settings_flush();
	int rc = fs_unmount(&littlefs_mnt);
	if (rc < 0) {
		LOG_ERR("Error unmounting littlefs [%d]", rc);
	}
	k_yield();
	sys_poweroff();
}

// hold the top two buttons, then let go
void check_power_off(){
	static int64_t hold_until;
	bool combo = button_held[BUTTON_TOP_RIGHT] && button_held[BUTTON_TOP_LEFT] &&
		     !button_held[BUTTON_BOTTOM_RIGHT] && !button_held[BUTTON_BOTTOM_LEFT];
	if (!combo || update_approval_waiting()) {
		hold_until = 0;
		return;
	}
	if (hold_until == 0) {
		hold_until = k_uptime_get() + POWER_OFF_HOLD_MS;
		return;
	}
	if (k_uptime_get() < hold_until) {
		return;
	}
	// dark at once, off once released: a held button would wake the badge right away
	LOG_INF("Turning off once the buttons are released");
	regulator_disable(led_en);
	while (button_held[BUTTON_TOP_RIGHT] || button_held[BUTTON_TOP_LEFT]) {
		k_sleep(K_MSEC(20));
	}
	k_sleep(K_MSEC(50));
	power_off_now();
}

// hold the bottom two buttons to make the file that is showing the default
// Bottom right held alone brightens, bottom left dims, in steps that grow with the
// brightness so the dark end is as slow to the eye as the bright one. Saved like a
// change from the app. The file does not change when it is let go.
void check_brightness_hold(){
	static int64_t next_step;
	int held = -1;

	if (button_held[BUTTON_BOTTOM_RIGHT] != button_held[BUTTON_BOTTOM_LEFT] &&
	    !button_held[BUTTON_TOP_RIGHT] && !button_held[BUTTON_TOP_LEFT]) {
		held = button_held[BUTTON_BOTTOM_RIGHT] ? BUTTON_BOTTOM_RIGHT : BUTTON_BOTTOM_LEFT;
	}
	int64_t now = k_uptime_get();
	// part of a combination or the upload prompt, or not held long enough yet
	if (held < 0 || update_approval_waiting() ||
	    (button_spent[held] && !next_step) || now - button_down_at[held] < BRIGHTNESS_HOLD_MS) {
		next_step = 0;
		return;
	}
	button_spent[held] = true;
	if (next_step && now < next_step) {
		return;
	}
	next_step = now + BRIGHTNESS_STEP_MS;

	int brightness = badge_settings_brightness();
	int step = MAX(1, brightness / 12);
	// not quite dark, which would look like the badge is off
	brightness = held == BUTTON_BOTTOM_RIGHT ? MIN(100, brightness + step) : MAX(1, brightness - step);
	badge_settings_set_brightness(brightness);
}

void check_set_default(){
	static int64_t hold_until;
	static bool done;
	bool combo = button_held[BUTTON_BOTTOM_RIGHT] && button_held[BUTTON_BOTTOM_LEFT] &&
		     !button_held[BUTTON_TOP_RIGHT] && !button_held[BUTTON_TOP_LEFT];
	if (!combo || update_approval_waiting()) {
		hold_until = 0;
		done = false;
		return;
	}
	if (done) {
		return;
	}
	if (hold_until == 0) {
		hold_until = k_uptime_get() + SET_DEFAULT_HOLD_MS;
	} else if (k_uptime_get() >= hold_until) {
		done = true;
		set_selection_as_default();
	}
}

// firmware up to v0.6 kept the static picture as raw pixels in default.dat
static void migrate_legacy_default(void)
{
	struct fs_dirent info;
	struct fs_file_t file;
	uint8_t raw[STRIP_NUM_PIXELS * 3];
	struct led_rgb legacy[STRIP_NUM_PIXELS];
	char set[BADGE_PATH_MAX + 1];

	if (fs_stat(LEGACY_DAT_PATH, &info) != 0) {
		return;
	}
	memset(raw, 0, sizeof(raw));
	fs_file_t_init(&file);
	if (fs_open(&file, LEGACY_DAT_PATH, FS_O_READ) < 0) {
		return;
	}
	ssize_t got = fs_read(&file, raw, sizeof(raw));
	fs_close(&file);
	if (got < 0) {
		return;
	}
	for (int i = 0; i < STRIP_NUM_PIXELS; i++) {
		legacy[i] = (struct led_rgb){.r = raw[i * 3], .g = raw[i * 3 + 1], .b = raw[i * 3 + 2]};
	}
	make_folder(MEDIA_ROOT "/" IPIXEL_PNG);
	if (pixels_to_png_file(legacy, STRIP_NUM_PIXELS, MEDIA_ROOT "/" IPIXEL_PNG,
			       MEDIA_ROOT "/.migrate.tmp") == 0) {
		LOG_INF("Converted default.dat to " IPIXEL_PNG);
		fs_unlink(LEGACY_DAT_PATH);
		badge_settings_default(set, sizeof(set));
		if (!set[0]) {
			badge_settings_set_default(IPIXEL_PNG, sizeof(IPIXEL_PNG) - 1);
		}
	}
}

static void handle_requests(void)
{
	atomic_val_t r = atomic_clear(&requests);
	if (r & REQUEST_SHOW_BATTERY) {
		display_battery();
	}
	if (r & REQUEST_RENDER) {
		render();
	}
	if (r & REQUEST_PREVIEW_PLAY) {
		play_preview();
	}
	if (r & REQUEST_PREVIEW_END) {
		end_preview();
	}
	if (r & REQUEST_SAVE_DRAWING) {
		make_folder(MEDIA_ROOT "/" IPIXEL_PNG);
		if (pixels_to_png_file(pixels_raw, STRIP_NUM_PIXELS, MEDIA_ROOT "/" IPIXEL_PNG,
				       MEDIA_ROOT "/.draw.tmp") == 0) {
			badge_settings_set_default(IPIXEL_PNG, sizeof(IPIXEL_PNG) - 1);
			r |= REQUEST_RELOAD;
		}
	}
	if (r & REQUEST_RELOAD) {
		// the file that was showing changed or went away, or there is a new default
		show_start();
	}
	if (r & REQUEST_RUN_SCRIPT) {
		// started again even if it already runs: the web UI uploaded a new version
		selected = atomic_get(&script_requested);
		display_state_set(DISPLAY_LOADING_LUA);
	}
	if (r & REQUEST_NEXT) {
		step_file(1);
	}
	if (r & REQUEST_PREVIOUS) {
		step_file(-1);
	}
}

int main(void)
{
	int err;
	int rc;
	regulator_enable(led_en);
	LOG_INF("build time: " __DATE__ " " __TIME__);

	k_sem_init(&sync, 0, 1);

	rc = STATS_INIT_AND_REG(smp_svr_stats, STATS_SIZE_32, "smp_svr_stats");
	if (rc < 0) {
		LOG_ERR("Error initializing stats system [%d]", rc);
	}

	// a blank partition is formatted by the mount
	storage_format_if_requested(STORAGE_PARTITION_ID);
	rc = fs_mount(&littlefs_mnt);
	if (rc < 0) {
		LOG_ERR("Error mounting littlefs [%d]", rc);
	}
	storage_ok = rc == 0;
	if (storage_ok) {
		badge_settings_load();
		migrate_legacy_default();
	}

	if (!device_is_ready(strip)) {
		LOG_ERR("LED strip device %s is not ready", strip->name);
		update_trial_failed();
		return 0;
	}
	// at power on and on waking, the badge shows its default file
	show_start();

	err = bt_enable(NULL);
	if (err) {
		LOG_INF("Bluetooth init failed (err %d)\n", err);
		update_trial_failed();
		return 0;
	}
	bt_gatt_cb_register(&gatt_callbacks);
	// not needed to start, so a failure is only logged
	battery_init();
	mgmt_callback_register(&smp_command_callback);

	LOG_INF("Bluetooth initialized\n");

	if (IS_ENABLED(CONFIG_SETTINGS)) {
		settings_load();
	}
	
	
	char addr_s[BT_ADDR_LE_STR_LEN];
	bt_addr_le_t addr = {0};
	size_t count = 1;
	bt_id_get(&addr, &count);
	bt_addr_le_to_str(&addr, addr_s, sizeof(addr_s));
	LOG_INF("Bluetooth Address: %s", addr_s);
	// the last four bytes of the address
	snprintk(default_name, sizeof(default_name), BADGE_NAME_PREFIX "COOL%.2s%.2s%.2s%.2s",
		 &addr_s[6], &addr_s[9], &addr_s[12], &addr_s[15]);
	apply_name();

	STATS_SET(smp_svr_stats, version_major, APP_VERSION_MAJOR);
	STATS_SET(smp_svr_stats, version_minor, APP_VERSION_MINOR);
	// tells update tools that uploads wait for button presses
	STATS_SET(smp_svr_stats, upload_approval, 1);


	k_work_init(&adv_work, adv_work_handler);
	advertising_start();

	
	bool prompting = false;
	uint32_t upload_permille;

	for (;;) {

		// STATS_INC(smp_svr_stats, ticks);
		if(update_approval_waiting()) {
			prompting = true;
			display_upload_prompt();
			k_sleep(K_MSEC(20));
		}else if(update_approval_progress(&upload_permille)) {
			// the picture or script pauses until the upload ends or stalls
			prompting = true;
			display_upload_progress(upload_permille);
			k_sleep(K_MSEC(40));
		}else{
			if(prompting) {
				prompting = false;
				render();
			}
			handle_requests();
			if(battery_shown_until && k_uptime_get() >= battery_shown_until) {
				battery_shown_until = 0;
				render();
			}
			display_state_process();
			if(current_kind() != MEDIA_LUA) {
				// left Lua mode, through a button, an upload, live drawing or a preview
				lua_anim_stop();
			}
			if(display_state == DISPLAY_GIF) {
				playback_animation(&current_animation);
				// until the next frame, but short enough to stay responsive
				k_sleep(K_MSEC(CLAMP(gif_next_frame_at - k_uptime_get(), 1, 20)));
			}else if(display_state == DISPLAY_LUA) {
				if(lua_anim_frame(pixels_raw, STRIP_NUM_PIXELS)) {
					render();
				}
				k_sleep(K_MSEC(5));
			}else{
				k_sleep(K_MSEC(50));
			}
		}
		k_sem_take(&sync, K_MSEC(1));
		check_for_recovery_mode();
		check_power_off();
		check_set_default();
		check_brightness_hold();
		update_trial_poll(storage_ok && bluetooth_ok);
		
	}
}

