/*
 * New firmware confirms itself after running fine for a while. Until then, a
 * reset makes MCUboot restore the previous image.
 */

#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/logging/log.h>

#ifdef CONFIG_BOARD_COOL_S_NRF52840_LOADER
#include <hal/nrf_power.h>
#endif

#include "update_trial.h"

LOG_MODULE_REGISTER(update_trial);

#define PROVEN_AFTER_MS	(30 * MSEC_PER_SEC)
/* a timer, so it also works if the main loop hangs */
#define GIVE_UP_AFTER	K_SECONDS(90)

static bool on_trial;

static void give_up(struct k_timer *timer)
{
	ARG_UNUSED(timer);
	sys_reboot(SYS_REBOOT_COLD);
}

static K_TIMER_DEFINE(give_up_timer, give_up, NULL);

#ifdef CONFIG_BOARD_COOL_S_NRF52840_LOADER
void update_trial_clear_starts(void)
{
	/* has to match fw_loader/src/field_boot.c, larger values are the format request */
	if (nrf_power_gpregret_get(NRF_POWER, 1) <= 3) {
		nrf_power_gpregret_set(NRF_POWER, 1, 0);
	}
}
#endif

void update_trial_poll(bool healthy)
{
#ifdef CONFIG_BOARD_COOL_S_NRF52840_LOADER
	if (healthy && k_uptime_get() >= PROVEN_AFTER_MS) {
		update_trial_clear_starts();
	}
#endif
	if (!on_trial || !healthy || k_uptime_get() < PROVEN_AFTER_MS) {
		return;
	}

	if (boot_write_img_confirmed() == 0) {
		on_trial = false;
		k_timer_stop(&give_up_timer);
		LOG_INF("New firmware works, confirmed it");
	}
}

void update_trial_failed(void)
{
	if (on_trial) {
		LOG_ERR("New firmware failed to start, reverting");
		sys_reboot(SYS_REBOOT_COLD);
	}
}

static int update_trial_init(void)
{
	/* the firmware loader keeps no previous image to go back to */
	if (IS_ENABLED(CONFIG_MCUBOOT_BOOTLOADER_MODE_FIRMWARE_UPDATER)) {
		return 0;
	}

	on_trial = !boot_is_img_confirmed();
	if (on_trial) {
		LOG_WRN("New firmware is on trial");
		k_timer_start(&give_up_timer, GIVE_UP_AFTER, K_NO_WAIT);
	}

	return 0;
}

SYS_INIT(update_trial_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
