// SPDX-License-Identifier: GPL-2.0-only
/*
 * fplinux-check: package-embedded
 *
 * fplinux-phoneme Canvas text without VM, phoneME or LVGL state; see
 * fplinux-pm-glyph.h. Host tests compile this file on its own.
 */
#include "fplinux-pm-glyph.h"

#include <limits.h>
#include <stddef.h>

#include <fplinux/fplinux-text-shaping.h>

struct fplinux_pm_font_choice fplinux_pm_font_choose(int style, int size)
{
	struct fplinux_pm_font_choice choice = {
		.slot = FPLINUX_PM_FONT_BODY,
		.underline = (style & FPLINUX_PM_STYLE_UNDERLINED) != 0,
	};

	switch (size) {
	case FPLINUX_PM_SIZE_LARGE:
		choice.slot = FPLINUX_PM_FONT_LARGE;
		break;
	case FPLINUX_PM_SIZE_SMALL:
		choice.slot = FPLINUX_PM_FONT_SMALL;
		break;
	default:
		break;
	}
	choice.synthetic_bold = (style & FPLINUX_PM_STYLE_BOLD) != 0 &&
				choice.slot != FPLINUX_PM_FONT_LARGE;
	return choice;
}

uint32_t fplinux_pm_utf16_next(const uint16_t *chars, int n, int *index)
{
	uint32_t unit = chars[(*index)++];
	uint32_t low;

	if (unit < 0xd800 || unit > 0xdfff)
		return unit;
	if (unit > 0xdbff || *index >= n)
		return 0xfffd;
	low = chars[*index];
	if (low < 0xdc00 || low > 0xdfff)
		return 0xfffd;
	++*index;
	return 0x10000 + ((unit - 0xd800) << 10) + (low - 0xdc00);
}

bool fplinux_pm_clip(const int16_t clip[4], int width, int height,
		     struct fplinux_pm_rect *out)
{
	out->x1 = clip[0] > 0 ? clip[0] : 0;
	out->y1 = clip[1] > 0 ? clip[1] : 0;
	out->x2 = clip[2] < width ? clip[2] : width;
	out->y2 = clip[3] < height ? clip[3] : height;
	return out->x1 < out->x2 && out->y1 < out->y2;
}

uint16_t fplinux_pm_blend(uint16_t bg, uint16_t fg, unsigned int coverage)
{
	/*
	 * The mask moves green to the upper half-word and leaves a gap of at
	 * least five bits above each field, so one multiplication by a 5-bit
	 * alpha blends all three: each field becomes
	 * bg + floor((fg - bg) * alpha / 32), the borrows of negative
	 * differences ending in the masked gaps.
	 */
	const uint32_t mask = 0x07e0f81f;
	uint32_t alpha = (coverage + 4) >> 3;
	uint32_t b = (bg | (uint32_t)bg << 16) & mask;
	uint32_t f = (fg | (uint32_t)fg << 16) & mask;
	uint32_t mix = ((((f - b) * alpha) >> 5) + b) & mask;

	return (uint16_t)(mix | mix >> 16);
}

void fplinux_pm_glyph_blend(const struct fplinux_pm_target *target,
			    const struct fplinux_pm_rect *clip, int x, int y,
			    const uint8_t *coverage, int stride, int box_w,
			    int box_h, bool bold, uint16_t color)
{
	int width = box_w + (bold ? 1 : 0);
	int col0 = clip->x1 > x ? clip->x1 - x : 0;
	int col1 = clip->x2 - x < width ? clip->x2 - x : width;
	int row0 = clip->y1 > y ? clip->y1 - y : 0;
	int row1 = clip->y2 - y < box_h ? clip->y2 - y : box_h;

	for (int row = row0; row < row1; ++row) {
		const uint8_t *line = coverage + (ptrdiff_t)row * stride;
		uint16_t *pixels =
			target->pixels + (ptrdiff_t)(y + row) * target->width;

		for (int col = col0; col < col1; ++col) {
			unsigned int alpha = col < box_w ? line[col] : 0;
			uint16_t *pixel = &pixels[x + col];

			if (bold && col > 0 && line[col - 1] > alpha)
				alpha = line[col - 1];
			if (alpha == 0xff)
				*pixel = color;
			else if (alpha)
				*pixel = fplinux_pm_blend(*pixel, color, alpha);
		}
	}
}

/*
 * The glyph of the code point at chars[*index], advancing *index: kerned
 * towards the next code point, '?' when the font lacks it and blank when the
 * font lacks '?' too.
 */
static void next_glyph(const struct fplinux_pm_font *font,
		       const uint16_t *chars, int n, int *index,
		       struct fplinux_pm_glyph *glyph)
{
	uint32_t letter = fplinux_pm_utf16_next(chars, n, index);
	int after = *index;
	uint32_t next = after < n ? fplinux_pm_utf16_next(chars, n, &after) : 0;

	if (font->glyph(font->context, letter, next, glyph) ||
	    font->glyph(font->context, '?', next, glyph))
		return;
	*glyph = (struct fplinux_pm_glyph){ 0 };
}

static void draw_glyph(const struct fplinux_pm_font *font,
		       const struct fplinux_pm_glyph *glyph,
		       const struct fplinux_pm_target *target,
		       const struct fplinux_pm_rect *clip, int x, int y,
		       bool bold, uint16_t color)
{
	int stride = 0;
	const uint8_t *coverage = font->coverage(font->context, &stride);

	if (coverage)
		fplinux_pm_glyph_blend(target, clip, x, y, coverage, stride,
				       glyph->box_w, glyph->box_h, bold, color);
	font->release(font->context);
}

struct text_paint {
	const struct fplinux_pm_target *target;
	const struct fplinux_pm_rect *clip;
	int baseline;
	uint16_t color;
};

static bool glyph_visible(const struct fplinux_pm_rect *clip, int64_t x,
			  int64_t y, int width, int height, bool bold)
{
	return width > 0 && height > 0 && x < clip->x2 && y < clip->y2 &&
	       x + width + bold > clip->x1 && y + height > clip->y1;
}

struct shaped_paint {
	const struct text_paint *text;
	int64_t x, y;
	bool bold;
};

static void draw_shaped_bitmap(const struct fplinux_text_bitmap *bitmap,
			       void *context)
{
	const struct shaped_paint *paint = context;
	const struct text_paint *text = paint->text;
	int64_t left = paint->x + bitmap->left;
	int64_t top = paint->y - bitmap->top;

	if (!bitmap->pixels || bitmap->stride > INT_MAX ||
	    bitmap->width >= INT_MAX || bitmap->rows > INT_MAX)
		return;
	if (glyph_visible(text->clip, left, top, (int)bitmap->width,
			  (int)bitmap->rows, paint->bold))
		fplinux_pm_glyph_blend(text->target, text->clip, (int)left,
				       (int)top, bitmap->pixels,
				       (int)bitmap->stride, (int)bitmap->width,
				       (int)bitmap->rows, paint->bold,
				       text->color);
}

static int64_t layout_shaped_run(const struct fplinux_text_run *run,
				 const struct text_paint *paint, int line,
				 int64_t pen, bool bold)
{
	int64_t extra_advance = 0;
	int cluster_pen = 0;

	if (!paint && !bold)
		return run->advance;
	for (size_t i = 0; i < run->count; ++i) {
		const struct fplinux_text_glyph *glyph = &run->glyphs[i];
		int64_t x;

		/* Advance bold once per advancing cluster so marks stay in place. */
		if (bold && i && glyph->cluster != run->glyphs[i - 1].cluster) {
			extra_advance += glyph->pen > cluster_pen;
			cluster_pen = glyph->pen;
		}
		x = pen + glyph->x + extra_advance;
		if (paint && x >= paint->clip->x1 - line &&
		    x < paint->clip->x2 + line) {
			struct shaped_paint bitmap = {
				.text = paint,
				.x = x,
				.y = (int64_t)paint->baseline - glyph->y,
				.bold = bold,
			};

			fplinux_text_bitmap(run, glyph->id, draw_shaped_bitmap,
					    &bitmap);
		}
	}
	return run->advance + extra_advance +
	       (bold && run->advance > cluster_pen);
}

static int64_t layout_text(const struct fplinux_pm_font *font,
			   const struct fplinux_pm_font_choice *choice,
			   const struct text_paint *paint, int x,
			   const uint16_t *chars, int n)
{
	const bool bold = choice->synthetic_bold;
	/* The large theme font is bold, but the Bangla font is regular. */
	const bool shaped_bold = bold || choice->slot == FPLINUX_PM_FONT_LARGE;
	const int line = font->line_height;
	int64_t pen = x;
	int index = 0;
	int fallback_end = 0;

	/* Glyphs starting a line height right of the clip cannot reach it. */
	while (index < n && (!paint || pen < paint->clip->x2 + line)) {
		struct fplinux_pm_glyph glyph;

		if (index >= fallback_end &&
		    fplinux_text_is_shaped(chars[index])) {
			struct fplinux_text_run run;
			unsigned int pixels = fplinux_text_size(line);
			int end = index + 1;

			/* Supported shaped letters and join controls are in the BMP. */
			while (end < n && fplinux_text_is_run_char(chars[end]))
				++end;
			if (fplinux_text_shape_utf16(chars + index, end - index,
						     pixels, &run)) {
				pen += layout_shaped_run(&run, paint, line, pen,
							 shaped_bold);
				index += (int)run.length;
				fplinux_text_run_release(&run);
				continue;
			}
			fallback_end = end;
		}
		next_glyph(font, chars, n, &index, &glyph);
		if (paint) {
			int64_t left = pen + glyph.ofs_x;
			int64_t top = (int64_t)paint->baseline - glyph.box_h -
				      glyph.ofs_y;

			if (glyph_visible(paint->clip, left, top, glyph.box_w,
					  glyph.box_h, bold))
				draw_glyph(font, &glyph, paint->target,
					   paint->clip, (int)left, (int)top,
					   bold, paint->color);
		}
		pen += glyph.advance + bold;
	}
	return pen;
}

int fplinux_pm_text_width(const struct fplinux_pm_font *font,
			  const struct fplinux_pm_font_choice *choice,
			  const uint16_t *chars, int n)
{
	int64_t width = layout_text(font, choice, NULL, 0, chars, n);

	return width < INT_MAX ? (int)width : INT_MAX;
}

/* Fills the rows y1 to y2 - 1 from x1 to x2 - 1, inside clip. */
static void fill(const struct fplinux_pm_target *target,
		 const struct fplinux_pm_rect *clip, int64_t x1, int y1,
		 int64_t x2, int y2, uint16_t color)
{
	if (x1 < clip->x1)
		x1 = clip->x1;
	if (x2 > clip->x2)
		x2 = clip->x2;
	if (y1 < clip->y1)
		y1 = clip->y1;
	if (y2 > clip->y2)
		y2 = clip->y2;
	for (int y = y1; y < y2; ++y) {
		uint16_t *row = target->pixels + (ptrdiff_t)y * target->width;

		for (int64_t x = x1; x < x2; ++x)
			row[x] = color;
	}
}

/* Rows from the baseline to the underline: LVGL's, else one. */
static int underline_offset(const struct fplinux_pm_font *font)
{
	return font->underline_position < 0 ? -font->underline_position : 1;
}

static int underline_thickness(const struct fplinux_pm_font *font)
{
	return font->underline_thickness > 0 ? font->underline_thickness : 1;
}

void fplinux_pm_text_draw(const struct fplinux_pm_font *font,
			  const struct fplinux_pm_font_choice *choice,
			  const struct fplinux_pm_target *target,
			  const struct fplinux_pm_rect *clip, uint16_t color,
			  int x, int y, const uint16_t *chars, int n)
{
	const int line = font->line_height;
	struct text_paint paint;
	int64_t pen;

	/* Nothing of a line this far above or below the clip reaches it. */
	if (y >= clip->y2 + line || y <= clip->y1 - 2 * line)
		return;
	paint = (struct text_paint){
		.target = target,
		.clip = clip,
		.baseline = y + line - font->base_line,
		.color = color,
	};
	pen = layout_text(font, choice, &paint, x, chars, n);
	if (choice->underline) {
		int top = paint.baseline + underline_offset(font);

		fill(target, clip, x, top, pen, top + underline_thickness(font),
		     color);
	}
}
