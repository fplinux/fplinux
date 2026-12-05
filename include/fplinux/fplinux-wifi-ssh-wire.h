/* SPDX-License-Identifier: MIT */
#ifndef FPLINUX_WIFI_SSH_WIRE_H
#define FPLINUX_WIFI_SSH_WIRE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FPLINUX_WIFI_SSH_RECORD_BYTES 256
#define FPLINUX_WIFI_SSH_FINGERPRINT_BYTES 64

struct fplinux_wifi_ssh_policy {
	bool enabled;
	unsigned int auth;
	bool allow_root;
};

struct fplinux_wifi_ssh_snapshot {
	struct fplinux_wifi_ssh_policy policy;
	bool has_password;
	bool has_key;
	bool root_has_password;
	bool root_has_key;
	char fingerprint[FPLINUX_WIFI_SSH_FINGERPRINT_BYTES];
};

bool fplinux_wifi_ssh_policy_encode(const struct fplinux_wifi_ssh_policy *policy,
				    uint8_t *data, size_t capacity,
				    size_t *length);
bool fplinux_wifi_ssh_policy_decode(const uint8_t *data, size_t length,
				    struct fplinux_wifi_ssh_policy *policy);
bool fplinux_wifi_ssh_snapshot_encode(
	const struct fplinux_wifi_ssh_snapshot *snapshot, uint8_t *data,
	size_t capacity, size_t *length);
bool fplinux_wifi_ssh_snapshot_decode(
	const uint8_t *data, size_t length,
	struct fplinux_wifi_ssh_snapshot *snapshot);

#endif
