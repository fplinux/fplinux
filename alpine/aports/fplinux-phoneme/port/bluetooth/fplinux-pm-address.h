/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_PM_ADDRESS_H
#define FPLINUX_PM_ADDRESS_H

#include <stdint.h>

/* Parse 12 hex digits with optional ':', '-' or blank separators. Returns 0
 * on success and -1 for a missing, short, long or non-hex address. */
int fplinux_pm_address_parse(const char *text, uint8_t address[6]);

/* Format six address bytes as the 12 uppercase hex digits used by JSR-82.
 * Returns 0 on success and -1 for a NULL argument. */
int fplinux_pm_address_text(const uint8_t address[6], char text[13]);

#endif /* FPLINUX_PM_ADDRESS_H */
