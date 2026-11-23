/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LV_TEXT_SHAPING_H
#define LV_TEXT_SHAPING_H

#include "lv_text_private.h"

#ifdef FPLINUX_TEXT_SHAPING
#include <fplinux/fplinux-text-shaping.h>

static inline bool lv_text_shaping_run(const char *text, uint32_t limit,
				       const lv_font_t *font,
				       struct fplinux_text_run *run)
{
	uint32_t end = 0;

	while (end < limit && text[end]) {
		uint32_t next = end;
		uint8_t size = lv_text_encoded_size(text + end);

		if (!size || size > limit - end ||
		    !fplinux_text_is_run_char(
			    lv_text_encoded_next(text, &next)))
			break;
		end = next;
	}
	return end &&
	       fplinux_text_shape_utf8(
		       text, end, fplinux_text_size(font->line_height), run);
}

/* Coalesce HarfBuzz clusters that cannot be separated without reshaping. */
static inline void lv_text_shaping_cluster(const struct fplinux_text_run *run,
					   size_t *index, uint32_t *end,
					   int32_t *width)
{
	const size_t first = *index;
	size_t next = first + 1;

	while (next < run->count &&
	       (run->glyphs[next].cluster == run->glyphs[next - 1].cluster ||
		run->glyphs[next].unsafe))
		next++;

	*end = next < run->count ? (uint32_t)run->glyphs[next].cluster :
				   (uint32_t)run->length;
	*width = (next < run->count ? run->glyphs[next].pen : run->advance) -
		 run->glyphs[first].pen;
	*index = next;
}

/* A caret or ellipsis inside a conjunct belongs at its first byte. */
static inline uint32_t lv_text_shaping_floor(const char *text, uint32_t length,
					     uint32_t offset,
					     const lv_font_t *font)
{
	if (offset == 0 || offset >= length || !text[offset])
		return offset;

	uint32_t start = offset;
	while (start > 0) {
		uint32_t previous = start;
		if (!fplinux_text_is_run_char(
			    lv_text_encoded_prev(text, &previous)))
			break;
		start = previous;
	}
	if (start == offset)
		return offset;

	while (start < offset) {
		struct fplinux_text_run run;
		uint32_t boundary = 0;

		if (!lv_text_shaping_run(text + start, length - start, font,
					 &run))
			break;
		if (run.length <= offset - start) {
			start += (uint32_t)run.length;
			fplinux_text_run_release(&run);
			continue;
		}
		for (size_t index = 0; index < run.count;) {
			uint32_t end;
			int32_t width;
			lv_text_shaping_cluster(&run, &index, &end, &width);
			if (start + end > offset)
				break;
			boundary = end;
		}
		fplinux_text_run_release(&run);
		return start + boundary;
	}
	return offset;
}
#endif

#endif
