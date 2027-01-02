/*
 * Copies console output to the Nordic UART Service for the web UI. Recent output
 * is buffered, so a new connection also sees what came before. Output only.
 *
 * Zephyr's nus-console snippet is not used as it would move the shell and
 * mcumgr away from USB.
 */

#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/sys/ring_buffer.h>
#include <zephyr/sys/printk-hooks.h>
#include <zephyr/sys/libc-hooks.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/services/nus.h>

#define BUFFER_SIZE 2048
/* bytes dropped at once when the buffer is full */
#define DROP_SIZE 64
/* MTU 247 minus the header */
#define CHUNK_MAX 244

#ifdef CONFIG_UART_CONSOLE
static const struct device *const usb_console = DEVICE_DT_GET(DT_CHOSEN(zephyr_console));
#else
/* the simulator's terminal */
static printk_hook_fn_t terminal_out;
#endif

RING_BUF_DECLARE(output, BUFFER_SIZE);
static struct k_spinlock lock;
static atomic_t subscribed;

/* Own queue, as sending may block */
static K_THREAD_STACK_DEFINE(send_stack, 1024);
static struct k_work_q send_queue;
static void send(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(send_work, send);

static void smallest_mtu(struct bt_conn *conn, void *data)
{
	uint16_t *mtu = data;
	struct bt_conn_info info;

	/* also gets those reserved for advertising */
	if (bt_conn_get_info(conn, &info) == 0 && info.state == BT_CONN_STATE_CONNECTED) {
		*mtu = MIN(*mtu, bt_gatt_get_mtu(conn));
	}
}

static void send(struct k_work *work)
{
	uint8_t chunk[CHUNK_MAX];

	ARG_UNUSED(work);
	while (atomic_get(&subscribed)) {
		uint16_t mtu = CHUNK_MAX + 3;
		bt_conn_foreach(BT_CONN_TYPE_LE, smallest_mtu, &mtu);

		k_spinlock_key_t key = k_spin_lock(&lock);
		uint32_t len = ring_buf_peek(&output, chunk, MIN(sizeof(chunk), mtu - 3));
		k_spin_unlock(&lock, key);
		if (len == 0) {
			return;
		}
		int rc = bt_nus_send(NULL, chunk, len);

		key = k_spin_lock(&lock);
		ring_buf_get(&output, NULL, len);
		k_spin_unlock(&lock, key);
		if (rc) {
			/* disconnected, keep the rest for the next connection */
			return;
		}
	}
}

static int console_out(int c)
{
	uint8_t byte = c;

#ifdef CONFIG_UART_CONSOLE
	if (device_is_ready(usb_console)) {
		if (c == '\n') {
			uart_poll_out(usb_console, '\r');
		}
		uart_poll_out(usb_console, byte);
	}
#else
	terminal_out(c);
#endif

	k_spinlock_key_t key = k_spin_lock(&lock);
	if (ring_buf_space_get(&output) == 0) {
		ring_buf_get(&output, NULL, DROP_SIZE);
	}
	ring_buf_put(&output, &byte, 1);
	k_spin_unlock(&lock, key);

	if (atomic_get(&subscribed)) {
		/* short delay to collect whole lines */
		k_work_schedule_for_queue(&send_queue, &send_work, K_MSEC(5));
	}
	return c;
}

static void notif_enabled(bool enabled, void *ctx)
{
	ARG_UNUSED(ctx);
	atomic_set(&subscribed, enabled);
	if (enabled) {
		k_work_schedule_for_queue(&send_queue, &send_work, K_NO_WAIT);
	}
}

static struct bt_nus_cb nus_callbacks = {
	.notif_enabled = notif_enabled,
};

static int nus_console_init(void)
{
	k_work_queue_start(&send_queue, send_stack, K_THREAD_STACK_SIZEOF(send_stack),
			   K_LOWEST_APPLICATION_THREAD_PRIO - 1, NULL);
	k_thread_name_set(&send_queue.thread, "nus_console");
	bt_nus_cb_register(&nus_callbacks, NULL);

	/* replaces the UART console's hooks */
#ifdef CONFIG_UART_CONSOLE
	__stdout_hook_install(console_out);
#else
	terminal_out = __printk_get_hook();
#endif
	__printk_hook_install(console_out);
	return 0;
}

SYS_INIT(nus_console_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
