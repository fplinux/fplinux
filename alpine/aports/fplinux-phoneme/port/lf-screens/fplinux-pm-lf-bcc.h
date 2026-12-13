/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_PM_LF_BCC_H
#define FPLINUX_PM_LF_BCC_H

/*
 * Signals the LCDUI owner that the modal BCC dialog ended. It posts one
 * PEER_CHANGED event with the reserved (-1,-1) marker; Display replays its
 * pending logical setCurrent and any pending alert removal through the
 * ordinary LCDUI path. No native screen pointer is retained here.
 */
void fplinux_pm_lf_bcc_modal_ended(void);

/* True while callScreenChange is between hide and show. */
bool fplinux_pm_lf_display_transition(void);

#endif
