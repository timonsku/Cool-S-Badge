/* Zephyr's Bluetooth USB class leaves out the empty packet after a transfer of only full packets */

#include <zephyr/drivers/usb/udc.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/usb/usbd.h>

int __real_usbd_ep_enqueue(const struct usbd_class_data *const c_data, struct net_buf *const buf);

static uint16_t packet_size(struct usbd_class_data *c_data, uint8_t ep)
{
	struct usb_desc_header **desc = c_data->api->get_desc(c_data, USBD_SPEED_FS);

	for (; desc && *desc; desc++) {
		const struct usb_ep_descriptor *found = (const void *)*desc;

		if (found->bDescriptorType == USB_DESC_ENDPOINT && found->bEndpointAddress == ep) {
			return sys_le16_to_cpu(found->wMaxPacketSize);
		}
	}
	return 0;
}

int __wrap_usbd_ep_enqueue(const struct usbd_class_data *const c_data, struct net_buf *const buf)
{
	uint8_t ep = udc_get_buf_info(buf)->ep;
	uint16_t size = USB_EP_DIR_IS_IN(ep) ? packet_size((void *)c_data, ep) : 0;

	if (size && buf->len && buf->len % size == 0) {
		udc_ep_buf_set_zlp(buf);
	}
	return __real_usbd_ep_enqueue(c_data, buf);
}
