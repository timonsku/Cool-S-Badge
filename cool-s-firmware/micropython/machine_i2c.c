/* The Zephyr port's machine.I2C without access to the badge's own devices */
#include <zephyr/drivers/i2c.h>

#include <py/runtime.h>
#include <ports/zephyr/zephyr_device.h>

#ifdef CONFIG_I2C
#define BUS_NODE DT_NODELABEL(i2c21)

static const uint16_t own_addresses[] = {
	DT_FOREACH_CHILD_STATUS_OKAY_SEP(BUS_NODE, DT_REG_ADDR, (,))
};

static const struct device *find_bus(mp_obj_t name)
{
	const struct device *dev = zephyr_device_find(name);

	/* zephyr_device_find() also finds devices that are no I2C bus */
	if (dev != DEVICE_DT_GET(BUS_NODE)) {
		mp_raise_ValueError(MP_ERROR_TEXT("not an I2C bus"));
	}
	return dev;
}

static int guarded_transfer(const struct device *dev, struct i2c_msg *msgs, uint8_t num_msgs,
			    uint16_t addr)
{
	/* the hardware ignores the upper bits */
	if (addr > 0x7f) {
		return -EINVAL;
	}
	for (size_t i = 0; i < ARRAY_SIZE(own_addresses); i++) {
		if (addr != own_addresses[i]) {
			continue;
		}
		/* scan() sends nothing and skips addresses that fail */
		if (num_msgs == 1 && msgs[0].len == 0) {
			return -EACCES;
		}
		mp_raise_msg_varg(&mp_type_OSError,
				  MP_ERROR_TEXT("address 0x%02x is used by the badge itself"), addr);
	}
	return i2c_transfer(dev, msgs, num_msgs, addr);
}

#define zephyr_device_find find_bus
#define i2c_transfer guarded_transfer
#include <ports/zephyr/machine_i2c.c>
#endif
