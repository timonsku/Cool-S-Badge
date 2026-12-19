/*
 * USB recovery from the app on rev1. Its MCUboot only looks at the button when
 * RESETREAS is empty, which no software restart leaves behind. So the app
 * restarts, clears RESETREAS and jumps to MCUboot without another reset.
 */
#include "usb_recovery.h"

#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/reboot.h>
#include <cmsis_core.h>
#include <hal/nrf_power.h>
#include <pm_config.h>

/* shared with the format request in media_files.c */
#define RECOVERY_REGISTER 1
#define RECOVERY_MAGIC 0xB0

void usb_recovery_reboot(void)
{
	nrf_power_gpregret_set(NRF_POWER, RECOVERY_REGISTER, RECOVERY_MAGIC);
	sys_reboot(SYS_REBOOT_WARM);
}

/* Before the kernel and drivers, so MCUboot finds the chip as after a reset */
static int usb_recovery_enter(void)
{
	if (nrf_power_gpregret_get(NRF_POWER, RECOVERY_REGISTER) != RECOVERY_MAGIC) {
		return 0;
	}
	/* clear first, so this cannot loop */
	nrf_power_gpregret_set(NRF_POWER, RECOVERY_REGISTER, 0);
	nrf_power_resetreas_clear(NRF_POWER, UINT32_MAX);

	SCB->VTOR = PM_MCUBOOT_ADDRESS;
	__DSB();
	/* in assembly, as GCC turns a read from address 0 into a trap */
	__asm__ volatile("ldrd r2, r3, [%0]\n"
			 "msr control, %1\n"
			 "isb\n"
			 "msr msp, r2\n"
			 "bx r3\n"
			 :
			 : "r"(PM_MCUBOOT_ADDRESS), "r"(0)
			 : "r2", "r3", "memory");
	CODE_UNREACHABLE;
}

SYS_INIT(usb_recovery_enter, EARLY, 0);
