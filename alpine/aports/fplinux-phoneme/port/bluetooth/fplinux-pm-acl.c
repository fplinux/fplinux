/* SPDX-License-Identifier: GPL-2.0-only */
/* fplinux-check: package-embedded */
/*
 * One owner for the read-only HCI controller lookup and the exact-peer ACL
 * query. The adapter state queries, RFCOMM and L2CAP all observe the same
 * live connection through this file instead of reimplementing the HCI
 * ioctl sequence.
 */
#include "fplinux-pm-acl.h"

#include <errno.h>
#include <string.h>
#include <unistd.h>

#include <sys/ioctl.h>
#include <sys/socket.h>

#include "fplinux-pm-address.h"

static int hci_device_for_local(const uint8_t local[6], int *device)
{
	struct fplinux_hci_dev_list list;
	int hci;

	if (!device)
		return -1;
	for (size_t i = 0; i < 6; ++i) {
		if (local[i])
			goto find;
	}
	return -1;
find:
	hci = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI);
	if (hci < 0)
		return -1;
	memset(&list, 0, sizeof(list));
	list.dev_num =
		(uint16_t)(sizeof(list.dev_req) / sizeof(list.dev_req[0]));
	if (ioctl(hci, HCIGETDEVLIST, &list) < 0) {
		close(hci);
		return -1;
	}
	close(hci);
	for (size_t i = 0; i < list.dev_num; ++i) {
		struct hci_dev_info info;

		hci = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC,
			     BTPROTO_HCI);
		if (hci < 0)
			continue;
		memset(&info, 0, sizeof(info));
		info.dev_id = list.dev_req[i].dev_id;
		if (ioctl(hci, HCIGETDEVINFO, &info) == 0 &&
		    memcmp(info.bdaddr, local, 6) == 0) {
			*device = list.dev_req[i].dev_id;
			close(hci);
			return 0;
		}
		close(hci);
	}
	return -1;
}

int fplinux_pm_acl_query(const uint8_t local[6], const uint8_t peer[6],
			 uint16_t *handle, uint32_t *bits, const char **phase)
{
	struct fplinux_pm_acl_observation observation = { 0 };
	struct sockaddr_hci address;
	struct fplinux_hci_conn_info_req request;
	int device;
	int hci;
	int saved;

	if (handle)
		*handle = 0;
	if (!local || !peer) {
		if (bits)
			*bits = 0;
		if (phase)
			*phase = "invalid";
		return FPLINUX_PM_ACL_UNAVAILABLE;
	}
	if (hci_device_for_local(local, &device) != 0) {
		observation.controller_found = false;
		return fplinux_pm_acl_interpret(&observation, bits, phase);
	}
	observation.controller_found = true;
	memset(&address, 0, sizeof(address));
	address.hci_family = AF_BLUETOOTH;
	address.hci_dev = (uint16_t)device;
	address.hci_channel = HCI_CHANNEL_RAW;
	hci = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI);
	if (hci < 0) {
		observation.query_ok = false;
		return fplinux_pm_acl_interpret(&observation, bits, phase);
	}
	if (bind(hci, (struct sockaddr *)&address, sizeof(address)) < 0) {
		close(hci);
		observation.query_ok = false;
		return fplinux_pm_acl_interpret(&observation, bits, phase);
	}
	memset(&request, 0, sizeof(request));
	memcpy(request.bdaddr, peer, 6);
	request.type = ACL_LINK;
	if (ioctl(hci, HCIGETCONNINFO, &request) < 0) {
		saved = errno;
		close(hci);
		observation.query_ok = false;
		observation.no_link = saved == ENOENT;
		return fplinux_pm_acl_interpret(&observation, bits, phase);
	}
	close(hci);
	observation.query_ok = true;
	observation.link_mode = request.info.link_mode;
	if (handle)
		*handle = request.info.handle;
	return fplinux_pm_acl_interpret(&observation, bits, phase);
}

int fplinux_pm_acl_query_text(const char *local_text, const char *peer_text,
			      uint16_t *handle, uint32_t *bits,
			      const char **phase)
{
	uint8_t local[6];
	uint8_t peer[6];

	if (fplinux_pm_address_parse(local_text, local) != 0 ||
	    fplinux_pm_address_parse(peer_text, peer) != 0) {
		if (handle)
			*handle = 0;
		if (bits)
			*bits = 0;
		if (phase)
			*phase = "address-invalid";
		return FPLINUX_PM_ACL_UNAVAILABLE;
	}
	return fplinux_pm_acl_query(local, peer, handle, bits, phase);
}
