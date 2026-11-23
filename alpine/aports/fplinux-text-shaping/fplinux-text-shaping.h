/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_TEXT_SHAPING_H
#define FPLINUX_TEXT_SHAPING_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct fplinux_text_strike;

struct fplinux_text_glyph {
	uint32_t id;
	size_t cluster;
	int pen;
	int x;
	int y;
	bool unsafe;
};

struct fplinux_text_run {
	struct fplinux_text_glyph *glyphs;
	size_t count;
	size_t length;
	int advance;
	const struct fplinux_text_strike *strike;
};

struct fplinux_text_bitmap {
	const uint8_t *pixels;
	size_t stride;
	unsigned int width;
	unsigned int rows;
	int left;
	int top;
};

typedef void (*fplinux_text_bitmap_fn)(const struct fplinux_text_bitmap *bitmap,
				       void *context);

/* Supported script characters and danda may start a run. Join controls may
 * continue one. Adjacent supported scripts are shaped separately.
 */
bool fplinux_text_is_shaped(uint32_t codepoint);
bool fplinux_text_is_run_char(uint32_t codepoint);
unsigned int fplinux_text_size(unsigned int line_height);

/* Reserve the rows used by below-base vowels in the hinted text faces. */
unsigned int fplinux_text_baseline(unsigned int line_height,
				   unsigned int baseline);

/* Shape the first run at the start of text. Lengths and cluster offsets are in
 * UTF-8 bytes or native-endian UTF-16 code units. run->length reports the units
 * consumed. The nearest available strike supplies both positions and bitmaps.
 * Positions are whole pixels, with x including the pen and positive y above
 * the baseline. An unsafe glyph's cluster must be reshaped if used as a line
 * break. On failure the result is empty. Release a successful run before reusing
 * its output object.
 */
bool fplinux_text_shape_utf8(const char *text, size_t length,
			     unsigned int pixels, struct fplinux_text_run *run);
bool fplinux_text_shape_utf16(const uint16_t *text, size_t length,
			      unsigned int pixels,
			      struct fplinux_text_run *run);
void fplinux_text_run_release(struct fplinux_text_run *run);

/* The callback receives a borrowed 8-bit alpha mask and its bearings. It may
 * be empty. A positive top is above the baseline. The callback must finish
 * using the mask before returning.
 */
bool fplinux_text_bitmap(const struct fplinux_text_run *run, uint32_t id,
			 fplinux_text_bitmap_fn consume, void *context);

#ifdef __cplusplus
}
#endif

#endif
