/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * fplinux-check: package-embedded
 *
 * The app shell's services for natives (port/app/fplinux-pm-app.h) where
 * there is no app shell: weak definitions for the headless runner, which
 * links the same natives without a runtime connection. The app binary's
 * port/app/fplinux-pm-app.c defines them for real and takes precedence.
 */
#include "../app/fplinux-pm-app.h"

#include <stdbool.h>
#include <stddef.h>

__attribute__((weak)) struct fplinux_ui *fplinux_pm_app_ui(void)
{
	return NULL;
}

__attribute__((weak)) void fplinux_pm_app_loaded(void)
{
}

__attribute__((weak)) bool fplinux_pm_app_fixed_canvas_size(int *width,
							    int *height)
{
	(void)width;
	(void)height;
	return false;
}

__attribute__((weak)) bool fplinux_pm_app_numeric_keys(void)
{
	return false;
}

__attribute__((weak)) bool fplinux_pm_app_motorola_soft_keys(void)
{
	return false;
}

__attribute__((weak)) struct fplinux_ui_view_settings
fplinux_pm_app_view_settings(void)
{
	return fplinux_ui_view_settings_defaults();
}

__attribute__((weak)) bool fplinux_pm_app_set_fullscreen(bool fullscreen)
{
	(void)fullscreen;
	return false;
}

__attribute__((weak)) void
fplinux_pm_app_set_resize_handler(fplinux_pm_app_resize_fn handler,
				  void *context)
{
	(void)handler;
	(void)context;
}
