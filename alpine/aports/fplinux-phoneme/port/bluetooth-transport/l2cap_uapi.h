/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Minimal BR/EDR L2CAP userspace ABI for the standalone peer probe.
 *
 * The probe is built without the BlueZ userspace headers, so only the
 * structures and constants it actually uses are declared here. Field order,
 * widths and total sizes follow the kernel that this target runs
 * (UMS9117 7.3.5: include/net/bluetooth/bluetooth.h and
 * include/net/bluetooth/l2cap.h) and the BlueZ userspace mirrors
 * (lib/bluetooth/bluetooth.h and lib/bluetooth/l2cap.h). The kernel copies
 * these structures from userspace with fixed sizes, so the static asserts
 * below guard the ABI rather than the local coding style.
 */
#ifndef FPLINUX_L2CAP_UAPI_H
#define FPLINUX_L2CAP_UAPI_H

#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>

#ifndef AF_BLUETOOTH
#define AF_BLUETOOTH 31
#endif

#ifndef BTPROTO_L2CAP
#define BTPROTO_L2CAP 0
#endif

#ifndef SOL_L2CAP
#define SOL_L2CAP 6
#endif

#ifndef SOL_BLUETOOTH
#define SOL_BLUETOOTH 274
#endif

/* SOL_L2CAP options (struct l2cap_options and friends). */
#define L2CAP_OPTIONS 0x01
#define L2CAP_CONNINFO 0x02
#define L2CAP_LM 0x03

#define L2CAP_LM_MASTER 0x0001
#define L2CAP_LM_AUTH 0x0002
#define L2CAP_LM_ENCRYPT 0x0004
#define L2CAP_LM_TRUSTED 0x0008
#define L2CAP_LM_RELIABLE 0x0010
#define L2CAP_LM_SECURE 0x0020
#define L2CAP_LM_FIPS 0x0040

/* SOL_BLUETOOTH options. */
#define BT_SECURITY 4
/* Read-only raw BR/EDR L2CAP connection response; ENOENT when none was
 * recorded for this socket.  The existing ECONNREFUSED SO_ERROR is
 * unchanged. */
#define BT_L2CAP_CONNECT_RESULT 0x4003

/* BR/EDR L2CAP connection response result codes. */
#define L2CAP_CR_BAD_PSM 0x0002
#define L2CAP_CR_SEC_BLOCK 0x0003
#define L2CAP_CR_NO_MEM 0x0004

/* l2cap_options.mode values, from include/net/bluetooth/l2cap.h. */
#define L2CAP_MODE_BASIC 0x00
#define L2CAP_MODE_ERTM 0x03

#define BT_SECURITY_SDP 0
#define BT_SECURITY_LOW 1
#define BT_SECURITY_MEDIUM 2
#define BT_SECURITY_HIGH 3
#define BT_SECURITY_FIPS 4

/* BR/EDR PSM constraints applied by the kernel on bind/connect. */
#define L2CAP_PSM_DYN_START 0x1001

#define BDADDR_BREDR 0x00

typedef struct {
	uint8_t b[6];
} __attribute__((packed)) bdaddr_t;

struct sockaddr_l2 {
	sa_family_t l2_family;
	uint16_t l2_psm; /* __le16 */
	bdaddr_t l2_bdaddr;
	uint16_t l2_cid; /* __le16 */
	uint8_t l2_bdaddr_type;
};

struct l2cap_options {
	uint16_t omtu;
	uint16_t imtu;
	uint16_t flush_to;
	uint8_t mode;
	uint8_t fcs;
	uint8_t max_tx;
	uint16_t txwin_size;
};

struct l2cap_conninfo {
	uint16_t hci_handle;
	uint8_t dev_class[3];
};

struct bt_security {
	uint8_t level;
	uint8_t key_size;
};

_Static_assert(sizeof(bdaddr_t) == 6, "bdaddr_t is six bytes on the wire");

_Static_assert(offsetof(struct sockaddr_l2, l2_family) == 0,
	       "sockaddr_l2.l2_family");
_Static_assert(offsetof(struct sockaddr_l2, l2_psm) == 2, "sockaddr_l2.l2_psm");
_Static_assert(offsetof(struct sockaddr_l2, l2_bdaddr) == 4,
	       "sockaddr_l2.l2_bdaddr");
_Static_assert(offsetof(struct sockaddr_l2, l2_cid) == 10,
	       "sockaddr_l2.l2_cid");
_Static_assert(offsetof(struct sockaddr_l2, l2_bdaddr_type) == 12,
	       "sockaddr_l2.l2_bdaddr_type");
_Static_assert(sizeof(struct sockaddr_l2) == 14, "sockaddr_l2 total size");

_Static_assert(offsetof(struct l2cap_options, omtu) == 0, "l2cap_options.omtu");
_Static_assert(offsetof(struct l2cap_options, imtu) == 2, "l2cap_options.imtu");
_Static_assert(offsetof(struct l2cap_options, flush_to) == 4,
	       "l2cap_options.flush_to");
_Static_assert(offsetof(struct l2cap_options, mode) == 6, "l2cap_options.mode");
_Static_assert(offsetof(struct l2cap_options, fcs) == 7, "l2cap_options.fcs");
_Static_assert(offsetof(struct l2cap_options, max_tx) == 8,
	       "l2cap_options.max_tx");
_Static_assert(offsetof(struct l2cap_options, txwin_size) == 10,
	       "l2cap_options.txwin_size");
_Static_assert(sizeof(struct l2cap_options) == 12, "l2cap_options total size");

_Static_assert(offsetof(struct l2cap_conninfo, hci_handle) == 0,
	       "l2cap_conninfo.hci_handle");
_Static_assert(offsetof(struct l2cap_conninfo, dev_class) == 2,
	       "l2cap_conninfo.dev_class");
_Static_assert(sizeof(struct l2cap_conninfo) == 6, "l2cap_conninfo total size");

_Static_assert(offsetof(struct bt_security, level) == 0, "bt_security.level");
_Static_assert(offsetof(struct bt_security, key_size) == 1,
	       "bt_security.key_size");
_Static_assert(sizeof(struct bt_security) == 2, "bt_security total size");

#endif /* FPLINUX_L2CAP_UAPI_H */
