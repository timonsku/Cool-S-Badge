/*
 * Starts the application from the loader on rev1. The MCUboot of shipped
 * badges knows no firmware loaders and starts the loader as its application.
 */

#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/retention/bootmode.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/reboot.h>

#include <cmsis_core.h>
#include <hal/nrf_gpio.h>
#include <hal/nrf_power.h>

#include <bootutil/bootutil_public.h>
#include <bootutil/image.h>
#include <ocrypto_sha256.h>

#include "field_boot.h"

#define APP_ADDR	DT_REG_ADDR(DT_NODELABEL(slot0_partition))
#define APP_SIZE	DT_REG_SIZE(DT_NODELABEL(slot0_partition))
#define LOADER_ADDR	DT_REG_ADDR(DT_NODELABEL(slot1_partition))
#define LOADER_SIZE	DT_REG_SIZE(DT_NODELABEL(slot1_partition))

/* The slots of the shipped MCUboot, see pm_static.yml */
#define FIELD_PRIMARY	0x12000
#define FIELD_SECONDARY	0x79000
#define FIELD_SLOT_SIZE	0x67000
#define SECTOR_SIZE	0x1000

#define FIELD_MCUBOOT_SIZE	60940
static const uint8_t field_mcuboot_sha256[] = {
	0x7f, 0x15, 0xf0, 0x13, 0xbf, 0x24, 0x01, 0x7b, 0x8a, 0xf4, 0x4f, 0x95, 0x55, 0x2e, 0x2d, 0x4a,
	0xa2, 0x17, 0x7d, 0x28, 0x5e, 0x7f, 0x4f, 0x11, 0x74, 0x48, 0xee, 0x63, 0x7c, 0xb2, 0xcd, 0x39,
};

/* GPREGRET holds the boot mode */
#define BOOT_MODE_REGISTER	0
/* GPREGRET2 counts failed starts, has to match update_trial.c. The app uses larger values. */
#define STARTS_REGISTER		1
#define STARTS_MAX		3
/* USB recovery request in the same register, has to match usb_recovery.c */
#define RECOVERY_MAGIC		0xB0

#define COMBO_HOLD_MS	3000
#define HANG_TIMEOUT	K_SECONDS(30)

BUILD_ASSERT(LOADER_ADDR == FIELD_PRIMARY);
BUILD_ASSERT(APP_ADDR + LOADER_SIZE <= FIELD_SECONDARY);

static const struct flash_area field_primary = {
	.fa_off = FIELD_PRIMARY,
	.fa_size = FIELD_SLOT_SIZE,
	.fa_dev = DEVICE_DT_GET(DT_CHOSEN(zephyr_flash_controller)),
};

static const struct flash_area field_secondary = {
	.fa_off = FIELD_SECONDARY,
	.fa_size = FIELD_SLOT_SIZE,
	.fa_dev = DEVICE_DT_GET(DT_CHOSEN(zephyr_flash_controller)),
};

/* Size of the intact image at addr that runs at run_addr, 0 if there is none */
static size_t image_size(uintptr_t addr, uintptr_t run_addr, size_t run_size)
{
	const uint8_t *image = (const uint8_t *)addr;
	struct image_tlv_info info;
	struct image_header hdr;
	uint8_t digest[ocrypto_sha256_BYTES];
	uint32_t reset;
	size_t hashed;
	size_t end;

	memcpy(&hdr, image, sizeof(hdr));
	if (hdr.ih_magic != IMAGE_MAGIC || hdr.ih_hdr_size != CONFIG_ROM_START_OFFSET ||
	    hdr.ih_img_size > run_size) {
		return 0;
	}
	hashed = hdr.ih_hdr_size + hdr.ih_img_size + hdr.ih_protect_tlv_size;
	if (hashed + sizeof(info) > run_size) {
		return 0;
	}

	memcpy(&reset, image + hdr.ih_hdr_size + sizeof(uint32_t), sizeof(reset));
	if (reset < run_addr + hdr.ih_hdr_size || reset >= run_addr + run_size) {
		return 0;
	}

	memcpy(&info, image + hashed, sizeof(info));
	end = hashed + info.it_tlv_tot;
	if (info.it_magic != IMAGE_TLV_INFO_MAGIC || end > run_size) {
		return 0;
	}

	for (size_t off = hashed + sizeof(info); off + sizeof(struct image_tlv) <= end;) {
		struct image_tlv tlv;

		memcpy(&tlv, image + off, sizeof(tlv));
		off += sizeof(tlv);
		if (tlv.it_type == IMAGE_TLV_SHA256 && tlv.it_len == sizeof(digest) &&
		    off + sizeof(digest) <= end) {
			ocrypto_sha256(digest, image, hashed);
			return memcmp(digest, image + off, sizeof(digest)) == 0 ? end : 0;
		}
		off += tlv.it_len;
	}

	return 0;
}

static bool app_valid(void)
{
	return image_size(APP_ADDR, APP_ADDR, APP_SIZE) != 0;
}

/* The bottom two buttons, the top left one starts MCUboot's USB recovery */
static bool combo_held(void)
{
	static const uint32_t pins[] = {
		NRF_DT_GPIOS_TO_PSEL(DT_NODELABEL(button2), gpios),
		NRF_DT_GPIOS_TO_PSEL(DT_NODELABEL(button3), gpios),
	};
	bool held = true;

	for (size_t i = 0; i < ARRAY_SIZE(pins); i++) {
		nrf_gpio_cfg_input(pins[i], NRF_GPIO_PIN_PULLUP);
	}
	k_busy_wait(100);
	for (int ms = 0; held && ms < COMBO_HOLD_MS; ms++) {
		for (size_t i = 0; i < ARRAY_SIZE(pins); i++) {
			held = held && nrf_gpio_pin_read(pins[i]) == 0;
		}
		if (held) {
			k_busy_wait(1000);
		}
	}
	for (size_t i = 0; i < ARRAY_SIZE(pins); i++) {
		nrf_gpio_cfg_default(pins[i]);
	}

	return held;
}

static FUNC_NORETURN void jump(uintptr_t vectors)
{
	SCB->VTOR = vectors;
	__DSB();
	/* in assembly, as GCC turns a read from address 0 into a trap */
	__asm__ volatile("ldrd r2, r3, [%0]\n"
			 "msr control, %1\n"
			 "isb\n"
			 "msr msp, r2\n"
			 "bx r3\n"
			 :
			 : "r"(vectors), "r"(0)
			 : "r2", "r3", "memory");
	CODE_UNREACHABLE;
}

/* Before the kernel and drivers, so the application finds the chip as after MCUboot */
static int start_application(void)
{
	uint8_t starts = nrf_power_gpregret_get(NRF_POWER, STARTS_REGISTER);

	if (starts == RECOVERY_MAGIC) {
		/* MCUboot only looks at the button when RESETREAS is empty */
		nrf_power_gpregret_set(NRF_POWER, STARTS_REGISTER, 0);
		nrf_power_resetreas_clear(NRF_POWER, UINT32_MAX);
		jump(DT_REG_ADDR(DT_NODELABEL(boot_partition)));
	}
	if (nrf_power_gpregret_get(NRF_POWER, BOOT_MODE_REGISTER) == BOOT_MODE_TYPE_BOOTLOADER) {
		nrf_power_gpregret_set(NRF_POWER, BOOT_MODE_REGISTER, BOOT_MODE_TYPE_NORMAL);
		return 0;
	}
	if (combo_held()) {
		return 0;
	}
	if (starts == STARTS_MAX) {
		nrf_power_gpregret_set(NRF_POWER, STARTS_REGISTER, 0);
		return 0;
	}
	if (!app_valid()) {
		return 0;
	}
	if (starts < STARTS_MAX) {
		nrf_power_gpregret_set(NRF_POWER, STARTS_REGISTER, starts + 1);
	}

	jump(APP_ADDR + CONFIG_ROM_START_OFFSET);
}

SYS_INIT(start_application, EARLY, 0);

/* MCUboot started this loader for the first time, a restart reverts it */
static bool on_trial(void)
{
	struct boot_swap_state state;

	return boot_read_swap_state(&field_primary, &state) == 0 &&
	       state.magic == BOOT_MAGIC_GOOD && state.image_ok == BOOT_FLAG_UNSET;
}

static bool mcuboot_known(void)
{
	/* volatile, as GCC turns reads from address 0 into a trap */
	const uint8_t *volatile mcuboot = (const uint8_t *)DT_REG_ADDR(DT_NODELABEL(boot_partition));
	uint8_t digest[ocrypto_sha256_BYTES];

	ocrypto_sha256(digest, mcuboot, FIELD_MCUBOOT_SIZE);

	return memcmp(digest, field_mcuboot_sha256, sizeof(digest)) == 0;
}

/*
 * Hands a loader uploaded into the application's partition to MCUboot, which
 * swaps it with this one. Safe to interrupt, MCUboot only acts on the magic
 * that boot_set_next() writes last.
 */
static void install_loader(void)
{
	size_t size = image_size(APP_ADDR, LOADER_ADDR, LOADER_SIZE);
	const struct flash_area *app;

	if (size == 0) {
		return;
	}
	if (flash_area_flatten(&field_secondary, FIELD_SLOT_SIZE - SECTOR_SIZE, SECTOR_SIZE) != 0 ||
	    flash_area_flatten(&field_secondary, 0, ROUND_UP(size, SECTOR_SIZE)) != 0) {
		return;
	}
	for (size_t off = 0; off < size; off += SECTOR_SIZE) {
		static uint8_t buf[SECTOR_SIZE];

		memcpy(buf, (const uint8_t *)APP_ADDR + off, sizeof(buf));
		if (flash_area_write(&field_secondary, off, buf, sizeof(buf)) != 0) {
			return;
		}
	}
	if (image_size(FIELD_SECONDARY, LOADER_ADDR, LOADER_SIZE) != size) {
		return;
	}
	/* erase the upload first, so a loader that gets reverted is not installed again */
	if (flash_area_open(FIXED_PARTITION_ID(slot0_partition), &app) != 0 ||
	    flash_area_flatten(app, 0, SECTOR_SIZE) != 0) {
		return;
	}
	if (boot_set_next(&field_secondary, false, false) == 0) {
		nrf_power_gpregret_set(NRF_POWER, BOOT_MODE_REGISTER, BOOT_MODE_TYPE_BOOTLOADER);
		sys_reboot(SYS_REBOOT_WARM);
	}
}

/* A timer, so it also works if the main loop hangs */
static void hang_expired(struct k_timer *timer)
{
	ARG_UNUSED(timer);
	sys_reboot(SYS_REBOOT_WARM);
}

static K_TIMER_DEFINE(hang_timer, hang_expired, NULL);

void field_boot_alive(void)
{
	k_timer_start(&hang_timer, HANG_TIMEOUT, K_NO_WAIT);
}

void field_boot_init(void)
{
	/* only tested with this one, so let the previous firmware come back */
	if (on_trial() && !mcuboot_known()) {
		sys_reboot(SYS_REBOOT_WARM);
	}
	install_loader();
}

bool field_boot_can_leave(void)
{
	return on_trial() || app_valid();
}

bool field_boot_accepts(const uint8_t *data, size_t len)
{
	struct image_header hdr;

	if (len < sizeof(hdr)) {
		return false;
	}
	memcpy(&hdr, data, sizeof(hdr));

	/* rev2's images have a larger header */
	return hdr.ih_magic == IMAGE_MAGIC && hdr.ih_hdr_size == CONFIG_ROM_START_OFFSET &&
	       (hdr.ih_flags & IMAGE_F_ROM_FIXED) &&
	       (hdr.ih_load_addr == APP_ADDR || hdr.ih_load_addr == LOADER_ADDR);
}

void field_boot_confirm(void)
{
	if (on_trial()) {
		(void)boot_set_next(&field_primary, true, true);
	}
}
