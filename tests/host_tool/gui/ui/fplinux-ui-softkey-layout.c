/* SPDX-License-Identifier: GPL-2.0-only */
#include "fplinux-ui-softkey-layout.h"

#include <stdio.h>
#include <string.h>

#define CHECK(condition)                                                   \
	do {                                                               \
		if (!(condition)) {                                        \
			fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, \
				#condition);                               \
			return 1;                                          \
		}                                                          \
	} while (0)

static int check_layout(void)
{
	static const struct {
		int width;
		int margin;
		int gap;
		bool has_centre;
		struct fplinux_softkey_box boxes[3];
	} cases[] = {
		{ 128, 4, 4, true, { { 4, 37 }, { 45, 38 }, { 87, 37 } } },
		{ 176, 6, 6, true, { { 6, 51 }, { 63, 50 }, { 119, 51 } } },
		{ 240, 8, 8, true, { { 8, 69 }, { 85, 70 }, { 163, 69 } } },
		{ 320, 6, 6, true, { { 6, 99 }, { 111, 98 }, { 215, 99 } } },
		/* Odd parent widths still centre OK exactly. */
		{ 239, 8, 8, true, { { 8, 69 }, { 85, 69 }, { 162, 69 } } },
		{ 241, 8, 8, true, { { 8, 70 }, { 86, 69 }, { 163, 70 } } },
		/* A narrow parent can run out of room for margins and gaps. */
		{ 7, 4, 4, true, { { 3, 0 }, { 3, 1 }, { 4, 0 } } },
		/* An empty OK slot leaves one gap between the two sides. */
		{ 128, 4, 4, false, { { 4, 58 }, { 64, 0 }, { 66, 58 } } },
		{ 240, 8, 8, false, { { 8, 108 }, { 120, 0 }, { 124, 108 } } },
		{ 241, 8, 8, false, { { 8, 108 }, { 120, 0 }, { 124, 109 } } },
	};
	struct fplinux_softkey_box boxes[3];

	for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
		fplinux_softkey_layout(cases[i].width, cases[i].margin,
				       cases[i].gap, cases[i].has_centre,
				       boxes);
		for (int slot = 0; slot < 3; ++slot) {
			CHECK(boxes[slot].width == cases[i].boxes[slot].width);
			CHECK(boxes[slot].x == cases[i].boxes[slot].x);
		}
	}
	return 0;
}

int main(int argc, char **argv)
{
	if (argc != 2)
		return 2;
	if (!strcmp(argv[1], "layout"))
		return check_layout();
	return 2;
}
