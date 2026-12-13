/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_PM_BCC_UI_H
#define FPLINUX_PM_BCC_UI_H

#include <stdbool.h>

struct fplinux_ui;

/*
 * Registers the phoneME shell as the visible BCC presenter. Without a shell
 * (headless run) no presenter exists and every request fails closed.
 */
void fplinux_pm_bcc_ui_open(struct fplinux_ui *ui);
void fplinux_pm_bcc_ui_close(void);

/* Wakes an idle VM after a dialog command or a cancelled request. */
void fplinux_pm_bcc_ui_set_wake(void (*wake)(void *), void *context);

/* A hidden shell must fail closed instead of showing a dialog. */
void fplinux_pm_bcc_ui_set_visible(bool visible);

/* Cancels a visible prompt and every waiting request. */
void fplinux_pm_bcc_ui_cancel(void);

/* True while the system dialog owns the top of the shell stack. */
bool fplinux_pm_bcc_ui_modal(void);

#endif
