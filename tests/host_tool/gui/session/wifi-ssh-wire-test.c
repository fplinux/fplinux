/* SPDX-License-Identifier: MIT */
#include "fplinux-wifi-ssh-wire.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void require(bool condition, const char *message)
{
	if (!condition) {
		fprintf(stderr, "FAIL: %s\n", message);
		exit(1);
	}
}

int main(void)
{
	static const uint8_t policy_bytes[] = { 0x83, 0xf5, 0x02, 0xf4 };
	static const uint8_t snapshot_bytes[] = {
		0x86, 0x83, 0xf5, 0x02, 0xf4, 0xf4, 0xf5, 0xf4, 0xf4, 0x6b, 'S',
		'H',  'A',  '2',  '5',	'6',  ':',  't',  'e',	's',  't',
	};
	struct fplinux_wifi_ssh_snapshot snapshot = {
		.policy = { true, 2, false },
		.has_key = true,
		.fingerprint = "SHA256:test",
	};
	struct fplinux_wifi_ssh_snapshot decoded;
	struct fplinux_wifi_ssh_policy policy;
	uint8_t output[256], invalid[256];
	size_t length;

	require(fplinux_wifi_ssh_policy_encode(&snapshot.policy, output,
					       sizeof(output), &length) &&
			length == sizeof(policy_bytes) &&
			!memcmp(output, policy_bytes, length),
		"policy exact bytes");
	require(fplinux_wifi_ssh_policy_decode(policy_bytes,
					       sizeof(policy_bytes), &policy) &&
			policy.enabled && policy.auth == 2 &&
			!policy.allow_root,
		"decode policy");
	require(fplinux_wifi_ssh_snapshot_encode(&snapshot, output,
						 sizeof(output), &length) &&
			length == sizeof(snapshot_bytes) &&
			!memcmp(output, snapshot_bytes, length),
		"snapshot exact bytes");
	require(fplinux_wifi_ssh_snapshot_decode(
			snapshot_bytes, sizeof(snapshot_bytes), &decoded) &&
			decoded.policy.enabled && decoded.policy.auth == 2 &&
			decoded.has_key &&
			!strcmp(decoded.fingerprint, "SHA256:test"),
		"decode snapshot");
	for (size_t i = 0; i < sizeof(snapshot_bytes); i++)
		require(!fplinux_wifi_ssh_snapshot_decode(snapshot_bytes, i,
							  &decoded),
			"reject truncated snapshot");
	memcpy(invalid, snapshot_bytes, sizeof(snapshot_bytes));
	invalid[sizeof(snapshot_bytes)] = 0;
	require(!fplinux_wifi_ssh_snapshot_decode(
			invalid, sizeof(snapshot_bytes) + 1, &decoded),
		"reject trailing bytes");
	invalid[3] = 0x04;
	require(!fplinux_wifi_ssh_snapshot_decode(
			invalid, sizeof(snapshot_bytes), &decoded),
		"reject unknown auth");
	invalid[3] = 0x02;
	invalid[5] = 0x00;
	require(!fplinux_wifi_ssh_snapshot_decode(
			invalid, sizeof(snapshot_bytes), &decoded),
		"reject integer in boolean field");
	invalid[5] = 0xf4;
	invalid[17] = 0;
	require(!fplinux_wifi_ssh_snapshot_decode(
			invalid, sizeof(snapshot_bytes), &decoded),
		"reject NUL in fingerprint");
	require(!fplinux_wifi_ssh_policy_decode((const uint8_t *)"1", 1,
						&policy),
		"reject old text policy");
	puts("Wi-Fi SSH CBOR: OK");
	return 0;
}
