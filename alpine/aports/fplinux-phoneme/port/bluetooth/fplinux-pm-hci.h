/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_PM_HCI_H
#define FPLINUX_PM_HCI_H

/*
 * Minimal HCI userspace ABI shared by the adapter state queries and the
 * RFCOMM/L2CAP live ACL checks. Only the read-only device and connection
 * inspection structures are declared here; no raw command is queued.
 */
#include <stddef.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/socket.h>

#ifndef AF_BLUETOOTH
#define AF_BLUETOOTH 31
#endif
#ifndef BTPROTO_HCI
#define BTPROTO_HCI 1
#endif

struct sockaddr_hci {
	sa_family_t hci_family;
	uint16_t hci_dev;
	uint16_t hci_channel;
};

#define HCI_CHANNEL_RAW 0
#define HCIGETDEVLIST _IOR('H', 210, int)
#define HCIGETDEVINFO _IOR('H', 211, int)
#define HCIGETCONNINFO _IOR('H', 213, int)
#define ACL_LINK 0x01
#define HCI_LM_AUTH 0x0002
#define HCI_LM_ENCRYPT 0x0004

struct hci_dev_stats {
	uint32_t err_rx;
	uint32_t err_tx;
	uint32_t cmd_tx;
	uint32_t evt_rx;
	uint32_t acl_tx;
	uint32_t acl_rx;
	uint32_t sco_tx;
	uint32_t sco_rx;
	uint32_t byte_rx;
	uint32_t byte_tx;
};

struct hci_dev_info {
	uint16_t dev_id;
	char name[8];
	uint8_t bdaddr[6];
	uint32_t flags;
	uint8_t type;
	uint8_t features[8];
	uint32_t pkt_type;
	uint32_t link_policy;
	uint32_t link_mode;
	uint16_t acl_mtu;
	uint16_t acl_pkts;
	uint16_t sco_mtu;
	uint16_t sco_pkts;
	struct hci_dev_stats stat;
};

struct hci_dev_req {
	uint16_t dev_id;
	uint32_t dev_opt;
};

struct hci_conn_info {
	uint16_t handle;
	uint8_t bdaddr[6];
	uint8_t type;
	uint8_t out;
	uint16_t state;
	uint32_t link_mode;
};

struct fplinux_hci_dev_list {
	uint16_t dev_num;
	struct hci_dev_req dev_req[32];
};

struct fplinux_hci_conn_info_req {
	uint8_t bdaddr[6];
	uint8_t type;
	uint8_t pad;
	struct hci_conn_info info;
};

_Static_assert(sizeof(struct sockaddr_hci) == 6, "sockaddr_hci size");
_Static_assert(sizeof(struct hci_dev_req) == 8, "hci_dev_req size");
_Static_assert(offsetof(struct fplinux_hci_dev_list, dev_req) == 4,
	       "hci_dev_list_req.dev_req");
_Static_assert(sizeof(struct hci_conn_info) == 16, "hci_conn_info size");
_Static_assert(offsetof(struct fplinux_hci_conn_info_req, info) == 8,
	       "hci_conn_info_req.conn_info");
_Static_assert(sizeof(struct fplinux_hci_conn_info_req) == 24,
	       "hci_conn_info_req full size");
_Static_assert(offsetof(struct hci_dev_info, bdaddr) == 10,
	       "hci_dev_info.bdaddr");
_Static_assert(offsetof(struct hci_dev_info, flags) == 16,
	       "hci_dev_info.flags");
_Static_assert(offsetof(struct hci_dev_info, stat) == 52, "hci_dev_info.stat");
_Static_assert(sizeof(struct hci_dev_stats) == 40, "hci_dev_stats size");
_Static_assert(sizeof(struct hci_dev_info) == 92, "hci_dev_info size");

#endif /* FPLINUX_PM_HCI_H */
