/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_UMS9117_JACK_STATE_H
#define FPLINUX_UMS9117_JACK_STATE_H

#include <linux/errno.h>

enum ums9117_jack_state {
	UMS9117_JACK_UNAVAILABLE = -ENODEV,
	UMS9117_JACK_UNPLUGGED,
	UMS9117_JACK_HEADPHONES,
};

#ifdef CONFIG_SND_UMS9117
enum ums9117_jack_state ums9117_jack_headphone_state(void);
#else
static inline enum ums9117_jack_state ums9117_jack_headphone_state(void)
{
	return UMS9117_JACK_UNAVAILABLE;
}
#endif

#endif
