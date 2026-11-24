/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_SESSION_BLUEALSA_H
#define FPLINUX_SESSION_BLUEALSA_H

#include <stdbool.h>
#include <stdint.h>

struct fplinux_session_bluealsa;

struct fplinux_session_bluealsa *fplinux_session_bluealsa_create(void);
void fplinux_session_bluealsa_destroy(struct fplinux_session_bluealsa *monitor);
int fplinux_session_bluealsa_fd(const struct fplinux_session_bluealsa *monitor);
void fplinux_session_bluealsa_dispatch(struct fplinux_session_bluealsa *monitor);

/* A pending snapshot cannot confirm presence or absence of a PCM. */
bool fplinux_session_bluealsa_known(
	const struct fplinux_session_bluealsa *monitor);
bool fplinux_session_bluealsa_available(
	const struct fplinux_session_bluealsa *monitor, const char *address);
const char *fplinux_session_bluealsa_first_available(
	const struct fplinux_session_bluealsa *monitor);
uint64_t fplinux_session_bluealsa_arrivals(
	const struct fplinux_session_bluealsa *monitor);

#endif
