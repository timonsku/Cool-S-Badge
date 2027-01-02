/*
 * Stands in for MCUboot, which swaps the slots for an update when the badge starts.
 * The images are only stored, the simulator always runs what it was built from.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/app_version.h>
#include <zephyr/init.h>
#include <zephyr/logging/log.h>
#include <zephyr/storage/flash_map.h>

#include <bootutil/bootutil_public.h>
#include <bootutil/image.h>

LOG_MODULE_REGISTER(bootloader_sim, LOG_LEVEL_INF);

#define SECTOR_SIZE 4096
#define SLOT_SIZE MIN(FIXED_PARTITION_SIZE(slot0_partition), FIXED_PARTITION_SIZE(slot1_partition))

/* only in a private header */
int boot_write_magic(const struct flash_area *fap);
int boot_write_image_ok(const struct flash_area *fap);
int boot_write_copy_done(const struct flash_area *fap);

/* What the update tools see of the simulator itself, its hash is all zeros */
static const struct {
	struct image_header header;
	uint8_t body[16];
	struct image_tlv_info info;
	struct image_tlv hash_info;
	uint8_t hash[64];
	uint8_t padding[8];
} __packed __aligned(4) own_image = {
	.header = {
		.ih_magic = IMAGE_MAGIC,
		.ih_hdr_size = sizeof(struct image_header),
		.ih_img_size = 16,
		.ih_ver = {APP_VERSION_MAJOR, APP_VERSION_MINOR, APP_PATCHLEVEL},
	},
	.info = {
		.it_magic = IMAGE_TLV_INFO_MAGIC,
		.it_tlv_tot = sizeof(struct image_tlv_info) + sizeof(struct image_tlv) + 64,
	},
	.hash_info = {.it_type = IMAGE_TLV_SHA512, .it_len = 64},
};
BUILD_ASSERT(sizeof(own_image) % 16 == 0, "not a multiple of rev2's flash blocks");

static int install_own_image(const struct flash_area *slot)
{
	int rc = flash_area_flatten(slot, 0, slot->fa_size);

	return rc ? rc : flash_area_write(slot, 0, &own_image, sizeof(own_image));
}

static int swap_slots(const struct flash_area *a, const struct flash_area *b)
{
	static uint8_t of_a[SECTOR_SIZE];
	static uint8_t of_b[SECTOR_SIZE];
	int rc = 0;

	/* the last sector has the flags */
	for (off_t off = 0; rc == 0 && off < SLOT_SIZE - SECTOR_SIZE; off += SECTOR_SIZE) {
		rc = flash_area_read(a, off, of_a, SECTOR_SIZE);
		rc = rc ? rc : flash_area_read(b, off, of_b, SECTOR_SIZE);
		rc = rc ? rc : flash_area_flatten(a, off, SECTOR_SIZE);
		rc = rc ? rc : flash_area_flatten(b, off, SECTOR_SIZE);
		rc = rc ? rc : flash_area_write(a, off, of_b, SECTOR_SIZE);
		rc = rc ? rc : flash_area_write(b, off, of_a, SECTOR_SIZE);
	}
	rc = rc ? rc : flash_area_flatten(a, a->fa_size - SECTOR_SIZE, SECTOR_SIZE);
	return rc ? rc : flash_area_flatten(b, b->fa_size - SECTOR_SIZE, SECTOR_SIZE);
}

static int start_image(void)
{
	const struct flash_area *active;
	const struct flash_area *other;
	uint32_t magic;
	int type;
	int rc = flash_area_open(FIXED_PARTITION_ID(slot0_partition), &active);

	rc = rc ? rc : flash_area_open(FIXED_PARTITION_ID(slot1_partition), &other);
	rc = rc ? rc : flash_area_read(active, 0, &magic, sizeof(magic));
	if (rc) {
		goto out;
	}

	type = boot_swap_type();
	if (magic != IMAGE_MAGIC) {
		rc = install_own_image(active);
	} else if (type == BOOT_SWAP_TYPE_TEST || type == BOOT_SWAP_TYPE_PERM ||
		   type == BOOT_SWAP_TYPE_REVERT) {
		rc = swap_slots(active, other);
		rc = rc ? rc : boot_write_copy_done(active);
		if (type != BOOT_SWAP_TYPE_TEST) {
			rc = rc ? rc : boot_write_image_ok(active);
		}
		rc = rc ? rc : boot_write_magic(active);
		LOG_INF("%s", type == BOOT_SWAP_TYPE_REVERT ? "Went back to the previous firmware"
							    : "Installed the firmware update");
	}
out:
	if (rc) {
		LOG_ERR("The firmware slots do not work: %d", rc);
	}
	return 0;
}

/* before update_trial.c looks at the flags */
SYS_INIT(start_image, APPLICATION, 0);
