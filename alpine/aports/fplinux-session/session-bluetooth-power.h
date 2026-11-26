/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_SESSION_BLUETOOTH_POWER_H
#define FPLINUX_SESSION_BLUETOOTH_POWER_H

#include <stdbool.h>
#include <stdint.h>

#include "fplinux-ui-session.h"

struct fplinux_session_bluetooth_power;

struct fplinux_session_bluetooth_power *
fplinux_session_bluetooth_power_create(void);
void fplinux_session_bluetooth_power_destroy(
	struct fplinux_session_bluetooth_power *power);
int fplinux_session_bluetooth_power_fd(
	const struct fplinux_session_bluetooth_power *power);
struct fplinux_ui_bluetooth_power_status fplinux_session_bluetooth_power_state(
	const struct fplinux_session_bluetooth_power *power);
bool fplinux_session_bluetooth_power_discoverable(
	const struct fplinux_session_bluetooth_power *power);
bool fplinux_session_bluetooth_power_link_active(
	const struct fplinux_session_bluetooth_power *power);
/* Queues a request and returns zero, or a positive errno on rejection. */
int fplinux_session_bluetooth_power_request(
	struct fplinux_session_bluetooth_power *power, bool on,
	uint64_t now_ms);
void fplinux_session_bluetooth_power_dispatch(
	struct fplinux_session_bluetooth_power *power);
/* Run after dispatch or at the returned monotonic deadline. Zero means idle. */
uint64_t fplinux_session_bluetooth_power_advance(
	struct fplinux_session_bluetooth_power *power, uint64_t now_ms);

#endif
