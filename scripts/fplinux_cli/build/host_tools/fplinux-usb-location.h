/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_USB_LOCATION_H
#define FPLINUX_USB_LOCATION_H

#include <libusb-1.0/libusb.h>

enum { FPLINUX_USB_LOCATION_AMBIGUOUS = 1 };

/* Return zero, a libusb error, or FPLINUX_USB_LOCATION_AMBIGUOUS. */
int fplinux_open_bootrom_usb_location(const char *location,
				      libusb_device_handle **handle);

#endif
