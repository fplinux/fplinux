/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_PM_RFCOMM_UAPI_H
#define FPLINUX_PM_RFCOMM_UAPI_H

#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>

#ifndef AF_BLUETOOTH
#define AF_BLUETOOTH 31
#endif
#ifndef BTPROTO_RFCOMM
#define BTPROTO_RFCOMM 3
#endif
#ifndef SOL_RFCOMM
#define SOL_RFCOMM 18
#endif
#ifndef SOL_BLUETOOTH
#define SOL_BLUETOOTH 274
#endif

struct sockaddr_rc {
	sa_family_t rc_family;
	uint8_t rc_bdaddr[6];
	uint8_t rc_channel;
};

#define RFCOMM_CONNINFO 0x02
struct rfcomm_conninfo {
	uint16_t hci_handle;
	uint8_t dev_class[3];
};

#define RFCOMM_LM 0x03
#define RFCOMM_HOLD_CHANNEL 0x04
#define RFCOMM_LM_AUTH 0x0002
#define RFCOMM_LM_ENCRYPT 0x0004

/* Linux Bluetooth security levels, from include/net/bluetooth/bluetooth.h. */
#define BT_SECURITY 4
struct bt_security {
	uint8_t level;
	uint8_t key_size;
};
#define BT_SECURITY_MEDIUM 2

_Static_assert(offsetof(struct sockaddr_rc, rc_family) == 0,
	       "sockaddr_rc.rc_family");
_Static_assert(offsetof(struct sockaddr_rc, rc_bdaddr) == 2,
	       "sockaddr_rc.rc_bdaddr");
_Static_assert(offsetof(struct sockaddr_rc, rc_channel) == 8,
	       "sockaddr_rc.rc_channel");
_Static_assert(sizeof(struct sockaddr_rc) == 10, "sockaddr_rc size");
_Static_assert(sizeof(struct rfcomm_conninfo) == 6, "rfcomm_conninfo size");

#endif
