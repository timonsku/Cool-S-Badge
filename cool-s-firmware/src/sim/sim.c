/* See sim.h */
#include "sim.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/fs/fs.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/reboot.h>

#include <cmdline.h>
#include <posix_board_if.h>
#include <posix_native_task.h>
#include <zephyr/arch/posix/posix_trace.h>

#include "media_files.h"
#include "script.h"
#include "sim_host.h"
#include "usb_recovery.h"

LOG_MODULE_REGISTER(sim);

#define POLL_MS 200
#define SCRIPT_MAX (96 * 1024)
/* also in tools/sim.py */
#define SIM_EXIT_RESTART 75

static char *script_file;
static int number;
/* when the file was changed, of the version that runs and at the last look */
static long long loaded;
static long long seen;

static void add_options(void)
{
	static struct args_struct_t options[] = {
		{.is_mandatory = false,
		 .option = "script",
		 .name = "file",
		 .type = 's',
		 .dest = &script_file,
		 .descript = "Python or Lua script to run, again whenever the file changes"},
		{.is_mandatory = false,
		 .option = "number",
		 .name = "n",
		 .type = 'i',
		 .dest = &number,
		 .descript = "Number of this badge, for its window"},
		ARG_TABLE_ENDMARKER,
	};

	native_add_command_line_opts(options);
}
NATIVE_TASK(add_options, PRE_BOOT_1, 10);

static int set_window(void)
{
	if (number > 0) {
		sim_host_window(number);
	}
	return 0;
}
SYS_INIT(set_window, APPLICATION, 0);

void sim_create_identity(void)
{
	bt_addr_le_t addr = {.type = BT_ADDR_LE_RANDOM};
	/* a whole block of rev2's flash */
	uint8_t data[16];
	const struct flash_area *area;
	int rc = flash_area_open(FIXED_PARTITION_ID(identity_partition), &area);

	if (rc == 0) {
		rc = flash_area_read(area, 0, data, sizeof(data));
	}
	memcpy(addr.a.val, data, sizeof(addr.a.val));
	if (rc == 0 && bt_addr_eq(&addr.a, &(bt_addr_t){{0xff, 0xff, 0xff, 0xff, 0xff, 0xff}})) {
		sim_host_random(data, sizeof(data));
		memcpy(addr.a.val, data, sizeof(addr.a.val));
		BT_ADDR_SET_STATIC(&addr.a);
		memcpy(data, addr.a.val, sizeof(addr.a.val));
		rc = flash_area_write(area, 0, data, sizeof(data));
	}
	if (rc == 0) {
		rc = bt_id_create(&addr, NULL);
	}
	if (rc < 0) {
		LOG_ERR("Could not set the Bluetooth address: %d", rc);
	}
}

/* Copies the script to the badge's storage and runs it from there */
static void run_script(void)
{
	static uint8_t data[SCRIPT_MAX + 1];
	char path[MEDIA_PATH_MAX];
	const char *slash = strrchr(script_file, '/');
	const char *name = slash ? slash + 1 : script_file;
	const char *ending = strrchr(name, '.');
	const char *dir = ending && strcmp(ending, ".lua") == 0 ? "lua" : "py";
	long len = sim_host_read(script_file, data, sizeof(data));

	if (len < 0 || len > SCRIPT_MAX) {
		LOG_ERR("%s is not readable or longer than %d bytes", script_file, SCRIPT_MAX);
		return;
	}
	snprintf(path, sizeof(path), MEDIA_ROOT "/%s", dir);
	if (fs_stat(path, &(struct fs_dirent){0}) < 0) {
		(void)fs_mkdir(path);
	}
	if (snprintf(path, sizeof(path), MEDIA_ROOT "/%s/%s", dir, name) >= (int)sizeof(path)) {
		LOG_ERR("The name %s is too long", name);
		return;
	}

	int rc = file_write_replace(path, MEDIA_ROOT "/.sim.tmp", data, len);

	if (rc == 0) {
		rc = display_run_script(dir, name);
	}
	if (rc < 0) {
		LOG_ERR("Could not run %s: %d", name, rc);
	}
}

static void watch(struct k_work *work)
{
	long long changed = sim_host_changed(script_file);

	/* unchanged since the last look, so it is not being written any more */
	if (changed >= 0 && changed != loaded && changed == seen) {
		loaded = changed;
		run_script();
	}
	seen = changed;
	k_work_schedule(k_work_delayable_from_work(work), K_MSEC(POLL_MS));
}
static K_WORK_DELAYABLE_DEFINE(watch_work, watch);

void sim_watch_script(void)
{
	if (!script_file) {
		return;
	}
	loaded = seen = sim_host_changed(script_file);
	if (loaded < 0) {
		posix_print_error_and_exit("Cannot open %s\n", script_file);
	}
	run_script();
	k_work_schedule(&watch_work, K_NO_WAIT);
}

void sim_script_ran(unsigned int us)
{
	static unsigned int waiting;

	/* collected, as each wait is slow */
	waiting += us;
	if (waiting >= 250) {
		k_busy_wait(waiting);
		waiting = 0;
	}
}

/* tools/sim.py starts it again */
void sys_arch_reboot(int type)
{
	ARG_UNUSED(type);
	posix_exit(SIM_EXIT_RESTART);
}

/* There is no bootloader */
void usb_recovery_reboot(void)
{
	sys_reboot(SYS_REBOOT_COLD);
}
