/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_SESSION_WIFI_STORE_H
#define FPLINUX_SESSION_WIFI_STORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

struct fplinux_session_wifi_store;

struct fplinux_session_wifi_saved {
	uint32_t id;
	unsigned char ssid[32];
	size_t ssid_length;
	bool hidden;
};

struct fplinux_session_wifi_store *fplinux_session_wifi_store_read(FILE *input);
void fplinux_session_wifi_store_free(struct fplinux_session_wifi_store *store);
size_t fplinux_session_wifi_store_count(
	const struct fplinux_session_wifi_store *store);
void fplinux_session_wifi_store_profile(
	const struct fplinux_session_wifi_store *store, size_t index,
	struct fplinux_session_wifi_saved *saved);
bool fplinux_session_wifi_store_forget(struct fplinux_session_wifi_store *store,
				       uint32_t id);
bool fplinux_session_wifi_store_write(
	const struct fplinux_session_wifi_store *store, FILE *output);
bool fplinux_session_wifi_store_config(
	const struct fplinux_session_wifi_store *store, FILE *config);
bool fplinux_session_wifi_store_encode(FILE *config, FILE *output);

#endif
