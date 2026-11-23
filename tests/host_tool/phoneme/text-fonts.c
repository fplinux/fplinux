/* SPDX-License-Identifier: GPL-2.0-only */
#include "fplinux-ui-fonts.h"
#include "fplinux-ui-profile.h"
#include "fplinux-pm-glyph.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct native_font {
	const lv_font_t *font;
	lv_font_glyph_dsc_t glyph;
	lv_draw_buf_t *buffer;
};

enum { WIDTH = 128, HEIGHT = 32 };

static const struct fplinux_pm_rect full_clip = { 0, 0, WIDTH, HEIGHT };

static bool describe(void *context, uint32_t letter, uint32_t next,
		     struct fplinux_pm_glyph *out)
{
	struct native_font *native = context;

	if (!lv_font_get_glyph_dsc(native->font, &native->glyph, letter, next))
		return false;
	assert(!native->glyph.is_placeholder);
	*out = (struct fplinux_pm_glyph){
		.advance = native->glyph.adv_w,
		.box_w = native->glyph.box_w,
		.box_h = native->glyph.box_h,
		.ofs_x = native->glyph.ofs_x,
		.ofs_y = native->glyph.ofs_y,
	};
	return true;
}

static const uint8_t *coverage(void *context, int *stride)
{
	struct native_font *native = context;

	native->buffer = lv_draw_buf_create(native->glyph.box_w,
					    native->glyph.box_h,
					    LV_COLOR_FORMAT_A8, LV_STRIDE_AUTO);
	assert(native->buffer);
	assert(lv_font_get_glyph_bitmap(&native->glyph, native->buffer) ==
	       native->buffer);
	*stride = (int)native->buffer->header.stride;
	return native->buffer->data;
}

static void release(void *context)
{
	struct native_font *native = context;

	lv_font_glyph_release_draw_data(&native->glyph);
	lv_draw_buf_destroy(native->buffer);
	native->buffer = NULL;
}

static struct fplinux_pm_font font_metrics(struct native_font *native)
{
	return (struct fplinux_pm_font){
		.line_height = native->font->line_height,
		.base_line = native->font->base_line,
		.underline_position = native->font->underline_position,
		.underline_thickness = native->font->underline_thickness,
		.glyph = describe,
		.coverage = coverage,
		.release = release,
		.context = native,
	};
}

static void render(const struct fplinux_pm_font *font,
		   const struct fplinux_pm_font_choice *choice,
		   const uint16_t *text, int length, int x, int y,
		   const struct fplinux_pm_rect *clip,
		   uint16_t pixels[HEIGHT][WIDTH])
{
	const struct fplinux_pm_target target = {
		.pixels = &pixels[0][0],
		.width = WIDTH,
		.height = HEIGHT,
	};

	memset(pixels, 0, HEIGHT * WIDTH * sizeof(uint16_t));
	fplinux_pm_text_draw(font, choice, &target, clip, 0xffff, x, y, text,
			     length);
}

static void draw(const struct fplinux_pm_font *font,
		 const struct fplinux_pm_font_choice *choice,
		 const uint16_t *text, int length,
		 uint16_t pixels[HEIGHT][WIDTH])
{
	unsigned int ink = 0;

	render(font, choice, text, length, 0, 0, &full_clip, pixels);
	for (int y = 0; y < HEIGHT; ++y) {
		for (int x = 0; x < WIDTH; ++x) {
			assert(pixels[y][x] == 0 || pixels[y][x] == 0xffff);
			if (!pixels[y][x])
				continue;
			assert(y < font->line_height);
			++ink;
		}
	}
	assert(ink > 0);
}

static void check_string(const struct fplinux_pm_font *font,
			 const struct fplinux_pm_font_choice *choice,
			 const lv_font_t *native, const uint16_t text[2],
			 const char *utf8)
{
	const uint16_t missing[] = { '?', '?' };
	uint16_t actual[HEIGHT][WIDTH], replacement[HEIGHT][WIDTH];
	lv_point_t size;
	int width;

	lv_text_get_size(&size, utf8, native, 0, 0, INT32_MAX,
			 LV_TEXT_FLAG_NONE);
	width = fplinux_pm_text_width(font, choice, text, 2);
	assert(width == size.x + (choice->synthetic_bold ? 2 : 0));
	draw(font, choice, text, 2, actual);
	draw(font, choice, missing, 2, replacement);
	assert(memcmp(actual, replacement, sizeof(actual)));
	if (choice->underline) {
		int y = font->line_height - font->base_line +
			(font->underline_position < 0 ?
				 -font->underline_position :
				 1);

		for (int x = 0; x < width; ++x)
			assert(actual[y][x] == 0xffff);
		assert(actual[y][width] == 0);
	}
}

static void check_slot(int size, enum fplinux_pm_font_slot slot, const char *id,
		       int line_height, int digit_advance)
{
	const uint16_t english[] = { 'A', 'V' };
	const uint16_t russian[] = { 0x401, 0x436 };
	const uint16_t digits[] = { '0', '1', '2', '3', '4',
				    '5', '6', '7', '8', '9' };
	struct native_font native = { .font = fplinux_ui_builtin_font(id) };
	struct fplinux_pm_font font;

	assert(native.font);
	assert(native.font->line_height == line_height);
	font = font_metrics(&native);
	for (int style = 0; style <= 5; ++style) {
		struct fplinux_pm_font_choice choice;
		bool bold = (style & 1) && slot != FPLINUX_PM_FONT_LARGE;

		if (style == 2 || style == 3)
			continue;
		choice = fplinux_pm_font_choose(style, size);
		assert(choice.slot == slot);
		assert(choice.synthetic_bold == bold);
		assert(choice.underline == ((style & 4) != 0));
		assert(fplinux_pm_text_width(&font, &choice, digits, 10) ==
		       10 * (digit_advance + (bold ? 1 : 0)));
		check_string(&font, &choice, native.font, english, "AV");
		check_string(&font, &choice, native.font, russian, "Ёж");
	}
}

static struct fplinux_pm_rect ink_bounds(uint16_t pixels[HEIGHT][WIDTH])
{
	struct fplinux_pm_rect bounds = { WIDTH, HEIGHT, 0, 0 };

	for (int y = 0; y < HEIGHT; ++y) {
		for (int x = 0; x < WIDTH; ++x) {
			if (!pixels[y][x])
				continue;
			if (bounds.x1 > x)
				bounds.x1 = x;
			if (bounds.y1 > y)
				bounds.y1 = y;
			if (bounds.x2 <= x)
				bounds.x2 = x + 1;
			if (bounds.y2 <= y)
				bounds.y2 = y + 1;
		}
	}
	return bounds;
}

static void check_bangla_samples(const struct fplinux_pm_font *font)
{
	/* HarfBuzz advances and FreeType ink bounds at 10 pixels, relative to
	 * the start of the line and the baseline in Noto Sans Bengali Regular.
	 */
	const struct {
		uint16_t text[4];
		int length;
		int advance;
		int bold_advance;
		struct fplinux_pm_rect bounds;
	} samples[] = {
		/* কি (pre-base vowel), ক্ষ (conjunct), কৌ (split vowel). */
		{ { 0x0995, 0x09bf }, 2, 11, 12, { -1, -10, 12, 0 } },
		{ { 0x0995, 0x09cd, 0x09b7 }, 3, 9, 10, { -1, -7, 9, 0 } },
		{ { 0x0995, 0x09cc }, 2, 15, 16, { 0, -10, 15, 1 } },
		/* ক্‌ষ (non-joiner retains the visible virama). */
		{ { 0x0995, 0x09cd, 0x200c, 0x09b7 },
		  4,
		  14,
		  16,
		  { -1, -7, 15, 3 } },
	};
	const struct fplinux_pm_font_choice plain =
		fplinux_pm_font_choose(0, 0);
	const struct fplinux_pm_font_choice bold = fplinux_pm_font_choose(
		FPLINUX_PM_STYLE_BOLD, FPLINUX_PM_SIZE_MEDIUM);
	const int left = 4, top = 4;
	const int baseline = top + font->line_height - font->base_line;
	uint16_t pixels[HEIGHT][WIDTH];

	for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); ++i) {
		const uint16_t *text = samples[i].text;
		int n = samples[i].length;
		struct fplinux_pm_rect actual;

		assert(fplinux_pm_text_width(font, &plain, text, n) ==
		       samples[i].advance);
		assert(fplinux_pm_text_width(font, &bold, text, n) ==
		       samples[i].bold_advance);
		render(font, &plain, text, n, left, top, &full_clip, pixels);
		actual = ink_bounds(pixels);
		assert(actual.x1 == left + samples[i].bounds.x1);
		assert(actual.x2 == left + samples[i].bounds.x2);
		assert(actual.y1 == baseline + samples[i].bounds.y1);
		assert(actual.y2 == baseline + samples[i].bounds.y2);
	}
}

static void check_mixed_bangla(const struct fplinux_pm_font *font,
			       const lv_font_t *native)
{
	/* AV বাংলা Ёж */
	const uint16_t text[] = { 'A',	  'V',	  ' ', 0x09ac, 0x09be, 0x0982,
				  0x09b2, 0x09be, ' ', 0x0401, 0x0436 };
	const uint16_t latin[] = { 'A', 'V', ' ' };
	const uint16_t cyrillic[] = { ' ', 0x0401, 0x0436 };
	const struct fplinux_pm_font_choice choice = fplinux_pm_font_choose(
		FPLINUX_PM_STYLE_BOLD | FPLINUX_PM_STYLE_UNDERLINED,
		FPLINUX_PM_SIZE_MEDIUM);
	const int start = 4, top = 4;
	const int bangla_width = 25; /* 23 px plus two advancing clusters. */
	uint16_t mixed[HEIGHT][WIDTH], sides[HEIGHT][WIDTH];
	lv_point_t leading, trailing;
	int leading_end, trailing_start, width, underline_y;

	lv_text_get_size(&leading, "AV", native, 0, 0, INT32_MAX,
			 LV_TEXT_FLAG_NONE);
	lv_text_get_size(&trailing, " Ёж", native, 0, 0, INT32_MAX,
			 LV_TEXT_FLAG_NONE);
	leading_end =
		start + leading.x + lv_font_get_glyph_width(native, ' ', 0) + 3;
	trailing_start = leading_end + bangla_width;
	width = trailing_start - start + trailing.x + 3;
	underline_y =
		top + font->line_height - font->base_line +
		(font->underline_position < 0 ? -font->underline_position : 1);
	assert(fplinux_pm_text_width(font, &choice, text, 11) == width);
	render(font, &choice, text, 11, start, top, &full_clip, mixed);
	render(font, &choice, latin, 3, start, top, &full_clip, sides);
	/* The first Bangla glyph overhangs one pixel into the preceding space. */
	for (int y = 0; y < HEIGHT; ++y)
		assert(!memcmp(mixed[y], sides[y],
			       (leading_end - 1) * sizeof(uint16_t)));
	render(font, &choice, cyrillic, 3, trailing_start, top, &full_clip,
	       sides);
	for (int y = 0; y < HEIGHT; ++y)
		assert(!memcmp(mixed[y] + trailing_start,
			       sides[y] + trailing_start,
			       (WIDTH - trailing_start) * sizeof(uint16_t)));
	for (int x = start; x < start + width; ++x)
		assert(mixed[underline_y][x] == 0xffff);
	assert(mixed[underline_y][start + width] == 0);
}

static void check_missing_bangla_glyph(const struct fplinux_pm_font *font)
{
	/* U+0984 uses the face's 6 px replacement glyph at 10 ppem. */
	const uint16_t text[] = { 'A', 0x0984, 0x0995, 'V' };
	const uint16_t prefix[] = { 'A' };
	const uint16_t suffix[] = { 0x0995, 'V' };
	const struct fplinux_pm_font_choice plain =
		fplinux_pm_font_choose(0, 0);
	uint16_t actual[HEIGHT][WIDTH], expected[HEIGHT][WIDTH];
	int gap = fplinux_pm_text_width(font, &plain, prefix, 1);
	int suffix_start = gap + 6;
	bool replacement_visible = false;

	assert(fplinux_pm_text_width(font, &plain, text, 4) ==
	       suffix_start + fplinux_pm_text_width(font, &plain, suffix, 2));
	render(font, &plain, text, 4, 0, 0, &full_clip, actual);
	render(font, &plain, suffix, 2, suffix_start, 0, &full_clip, expected);
	for (int y = 0; y < HEIGHT; ++y) {
		for (int x = gap; x < suffix_start; ++x)
			replacement_visible |= actual[y][x] != 0;
		assert(!memcmp(actual[y] + suffix_start,
			       expected[y] + suffix_start,
			       (WIDTH - suffix_start) * sizeof(uint16_t)));
	}
	assert(replacement_visible);
}

static void check_bangla(void)
{
	const struct fplinux_ui_profile_spec *profile = fplinux_ui_profile_spec(
		fplinux_ui_profile_for_screen(128, 128));
	struct native_font native = { .font = fplinux_ui_builtin_font(
					      profile->font_body) };
	const struct fplinux_pm_font font = font_metrics(&native);

	check_bangla_samples(&font);
	check_mixed_bangla(&font, native.font);
	check_missing_bangla_glyph(&font);
}

int main(int argc, char **argv)
{
	const struct fplinux_ui_profile_spec *profile;
	int height;

	assert(argc == 2);
	lv_init();
	if (!strcmp(argv[1], "bangla")) {
		check_bangla();
		lv_deinit();
		return 0;
	}
	height = atoi(argv[1]);
	assert(height == 128 || height == 160);
	profile = fplinux_ui_profile_spec(
		fplinux_ui_profile_for_screen(128, height));
	assert(profile);
	check_slot(FPLINUX_PM_SIZE_MEDIUM, FPLINUX_PM_FONT_BODY,
		   profile->font_body, 14, 7);
	check_slot(FPLINUX_PM_SIZE_SMALL, FPLINUX_PM_FONT_SMALL,
		   profile->font_legend, 14, 7);
	check_slot(FPLINUX_PM_SIZE_LARGE, FPLINUX_PM_FONT_LARGE,
		   profile->font_title, 17, 9);
	printf("128x%d: phoneME text preserves EN/RU metrics and pixel glyphs\n",
	       height);
	lv_deinit();
	return 0;
}
