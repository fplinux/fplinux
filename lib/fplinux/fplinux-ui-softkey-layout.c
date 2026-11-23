/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include "fplinux-ui-softkey-layout.h"

void fplinux_softkey_layout(int bar_width, int margin, int gap,
			    struct fplinux_softkey_box boxes[3])
{
	int available;
	int side;
	int centre;

	if (margin > bar_width / 2)
		margin = bar_width / 2;
	available = bar_width - 2 * margin;
	if (gap > available / 2)
		gap = available / 2;
	available -= 2 * gap;

	/* Keep side slots symmetric so OK stays exactly centred. */
	side = available / 3 + (available % 3 == 2);
	centre = available - 2 * side;
	boxes[0] = (struct fplinux_softkey_box){ margin, side };
	boxes[1] = (struct fplinux_softkey_box){ margin + side + gap, centre };
	boxes[2] = (struct fplinux_softkey_box){ bar_width - margin - side, side };
}
