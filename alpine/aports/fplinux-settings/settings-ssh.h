/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_SETTINGS_SSH_H
#define FPLINUX_SETTINGS_SSH_H

#include <stdbool.h>

struct fplinux_settings_ssh;
struct fplinux_ui;
struct fplinux_ui_event;

struct fplinux_settings_ssh *fplinux_settings_ssh_new(struct fplinux_ui *ui,
						      bool password_protected);
void fplinux_settings_ssh_free(struct fplinux_settings_ssh *ssh);
void fplinux_settings_ssh_show(struct fplinux_settings_ssh *ssh);
void fplinux_settings_ssh_reset(struct fplinux_settings_ssh *ssh);
bool fplinux_settings_ssh_shown(const struct fplinux_settings_ssh *ssh);
void fplinux_settings_ssh_event(struct fplinux_settings_ssh *ssh,
				const struct fplinux_ui_event *event);

#endif
