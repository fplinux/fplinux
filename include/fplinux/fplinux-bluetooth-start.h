/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_BLUETOOTH_START_H
#define FPLINUX_BLUETOOTH_START_H

#include <stdbool.h>

/* Return the sole writable start control, or -ENODEV, -EADDRINUSE or -errno. */
int fplinux_bluetooth_open_start(bool *on_demand);

#endif
