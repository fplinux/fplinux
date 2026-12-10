/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_FM_HOST_GPIO_CONSUMER_H
#define FPLINUX_FM_HOST_GPIO_CONSUMER_H

struct device;
struct gpio_desc {
	int value;
};

enum gpiod_flags {
	GPIOD_OUT_LOW = 0,
};

struct gpio_desc *gpiod_get_optional(struct device *dev, const char *con_id,
				     enum gpiod_flags flags);
void gpiod_put(struct gpio_desc *desc);
int gpiod_set_value_cansleep(struct gpio_desc *desc, int value);

#endif
