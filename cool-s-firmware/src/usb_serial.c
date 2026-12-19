/*
 * rev2's USB serial port. It is turned on and off with the USB voltage, as its
 * driver waits for that voltage when enabled, and enabling USB at boot would
 * keep the badge from starting on battery. The log goes to the debug UART
 * (zephyr,console) and is copied to USB here.
 */
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/init.h>
#include <zephyr/sys/iterable_sections.h>
#include <zephyr/sys/printk-hooks.h>
#include <zephyr/usb/usbd.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(usb_vbus);

static void usb_message(struct usbd_context *const ctx, const struct usbd_msg *const msg)
{
	int rc = 0;

	if (msg->type == USBD_MSG_VBUS_READY) {
		rc = usbd_enable(ctx);
	} else if (msg->type == USBD_MSG_VBUS_REMOVED) {
		rc = usbd_disable(ctx);
	}
	if (rc != 0 && rc != -EALREADY) {
		LOG_ERR("Could not switch USB (%d)", rc);
	}
}

static int usb_vbus_init(void)
{
	int rc = -ENODEV;

	/* the only one, from Zephyr's cdc_acm_serial.c */
	STRUCT_SECTION_FOREACH(usbd_context, ctx) {
		rc = usbd_msg_register_cb(ctx, usb_message);
	}
	return rc;
}

#ifdef CONFIG_UART_CONSOLE
static const struct device *const usb_uart = DEVICE_DT_GET(DT_CHOSEN(zephyr_shell_uart));
static printk_hook_fn_t console_out;

static int log_out(int c)
{
	if (c == '\n') {
		uart_poll_out(usb_uart, '\r');
	}
	uart_poll_out(usb_uart, c);
	return console_out(c);
}

static int usb_log_init(void)
{
	console_out = __printk_get_hook();
	__printk_hook_install(log_out);
	return 0;
}
SYS_INIT(usb_log_init, APPLICATION, 0);
#endif

/* before cdc_acm_serial.c, which starts the detection */
SYS_INIT(usb_vbus_init, APPLICATION, 0);
