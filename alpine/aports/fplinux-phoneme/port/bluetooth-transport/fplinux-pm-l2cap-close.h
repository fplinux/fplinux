/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_PM_L2CAP_CLOSE_H
#define FPLINUX_PM_L2CAP_CLOSE_H

/*
 * Serial deferred close owner for connected BR/EDR L2CAP descriptors.
 *
 * l2cap_close() (and kernel l2cap_sock_shutdown) can wait up to ten seconds
 * for ERTM ACKs even when the descriptor is non-blocking. close() must not
 * run on the VM thread. The product reserves one fixed queue slot before it
 * opens or accepts a connected descriptor; defer() consumes that reservation
 * and never allocates, starts a thread or closes on the VM thread. If the
 * reservation is unavailable, the connect/accept fails before a descriptor
 * exists. Listeners close directly and never enter this queue.
 */
int fplinux_pm_l2cap_close_init(void);
int fplinux_pm_l2cap_close_reserve(void);
void fplinux_pm_l2cap_close_release(void);
void fplinux_pm_l2cap_close_defer(int fd);

/*
 * Test-only deterministic drain/join. The product does not call this at VM
 * teardown: that would put a potentially ten-second ERTM ACK wait back on the
 * VM/UI thread. The process-lifetime worker continues to drain descriptors;
 * process exit closes whatever remains.
 */
#ifdef FPLINUX_PM_L2CAP_TEST
void fplinux_pm_l2cap_close_cleanup(void);
#endif

#endif /* FPLINUX_PM_L2CAP_CLOSE_H */
