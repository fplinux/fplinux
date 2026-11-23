/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <string.h>

#include <fplinux/fplinux-text-shaping.h>

/* Glyph IDs, clusters and positions for the pinned Noto Sans Bengali face. */
static const struct fplinux_text_glyph conjunct[] = {
	{ 135, 0, 0, 0, 0, false },
};

static const struct fplinux_text_glyph split_vowel[] = {
	{ 398, 0, 0, 0, 0, false },
	{ 25, 0, 6, 6, 0, false },
	{ 72, 0, 19, 19, 0, false },
};

static const struct fplinux_text_glyph blocked_conjunct[] = {
	{ 25, 0, 0, 0, 0, false },
	{ 70, 0, 13, 7, 0, false },
	{ 7, 6, 13, 13, 0, true },
	{ 54, 9, 13, 13, 0, false },
};

static const struct fplinux_text_glyph marked_vowel[] = {
	{ 60, 0, 0, 0, 0, false },
	{ 350, 0, 4, 11, 1, false },
	{ 25, 0, 4, 4, 0, false },
	{ 5, 0, 17, 17, 0, false },
};

static const struct fplinux_text_glyph danda_punctuation[] = {
	{ 60, 0, 0, 0, 0, false },
	{ 25, 0, 4, 4, 0, false },
	{ 105, 6, 17, 17, 0, false },
	{ 106, 9, 23, 23, 0, false },
};

static void check_glyphs(const struct fplinux_text_run *run,
			 const struct fplinux_text_glyph *expected,
			 size_t count, int advance)
{
	assert(run->count == count);
	assert(run->advance == advance);
	for (size_t i = 0; i < count; ++i) {
		const struct fplinux_text_glyph *glyph = &run->glyphs[i];
		assert(glyph->id == expected[i].id);
		assert(glyph->cluster == expected[i].cluster);
		assert(glyph->pen == expected[i].pen);
		assert(glyph->x == expected[i].x);
		assert(glyph->y == expected[i].y);
		assert(glyph->unsafe == expected[i].unsafe);
	}
}

static void check_utf8(const char *text,
		       const struct fplinux_text_glyph *expected, size_t count,
		       int advance)
{
	struct fplinux_text_run run;
	size_t length = strlen(text);
	assert(fplinux_text_shape_utf8(text, length, 16, &run));
	assert(run.length == length);
	check_glyphs(&run, expected, count, advance);
	fplinux_text_run_release(&run);
}

static void check_utf16(void)
{
	static const uint16_t text[] = { 0x0995, 0x09cd, 0x200c, 0x09b7,
					 0x042f };
	static const struct fplinux_text_glyph expected[] = {
		{ 25, 0, 0, 0, 0, false },
		{ 70, 0, 13, 7, 0, false },
		{ 7, 2, 13, 13, 0, true },
		{ 54, 3, 13, 13, 0, false },
	};
	struct fplinux_text_run run;
	assert(fplinux_text_shape_utf16(text, 5, 16, &run));
	assert(run.length == 4);
	check_glyphs(&run, expected, 4, 23);
	fplinux_text_run_release(&run);
}

struct ink {
	bool visible;
	int top;
	int bottom;
};

static void collect_ink(const struct fplinux_text_bitmap *bitmap, void *context)
{
	struct ink *ink = context;
	assert(bitmap->stride >= bitmap->width);
	ink->top = bitmap->top;
	ink->bottom = bitmap->top - (int)bitmap->rows;
	for (unsigned int y = 0; y < bitmap->rows; ++y)
		for (unsigned int x = 0; x < bitmap->width; ++x)
			ink->visible |= bitmap->pixels[y * bitmap->stride + x] >
					0;
}

static void check_raster(unsigned int pixels, int advance, int upper)
{
	const char text[] = u8"কি";
	struct fplinux_text_run run;
	assert(fplinux_text_shape_utf8(text, sizeof(text) - 1, pixels, &run));
	assert(run.count == 2);
	assert(run.advance == advance);
	assert(run.glyphs[0].id == 60);
	struct ink vowel = { 0 };
	assert(fplinux_text_bitmap(&run, run.glyphs[0].id, collect_ink,
				   &vowel));
	assert(vowel.visible);
	assert(vowel.top == upper);
	assert(vowel.bottom == 0);
	fplinux_text_run_release(&run);
}

static void check_bengali(void)
{
	check_utf8(u8"ক্ষ", conjunct, 1, 14);
	check_utf8(u8"কৌ", split_vowel, 3, 23);
	check_utf8(u8"ক্\u200cষ", blocked_conjunct, 4, 23);
	check_utf8(u8"কিঁ", marked_vowel, 4, 17);
	assert(fplinux_text_is_shaped(0x0964));
	assert(fplinux_text_is_shaped(0x0965));
	check_utf8(u8"কি।॥", danda_punctuation, 4, 33);
	check_utf16();
	check_raster(10, 11, 10);
	check_raster(18, 20, 16);
	check_raster(10, 11, 10);
	const char blocked[] = u8"ক্\u200cষ";
	struct fplinux_text_run run;
	assert(fplinux_text_shape_utf8(blocked, strlen(blocked), 16, &run));
	struct ink joiner = { 0 };
	assert(fplinux_text_bitmap(&run, run.glyphs[2].id, collect_ink,
				   &joiner));
	assert(!joiner.visible);
	fplinux_text_run_release(&run);
}

static void check_script_boundaries(void)
{
	const char mixed[] = u8"Aকি।॥Я";
	const size_t length = sizeof(mixed) - 1;
	const size_t bangla_start = 1;
	const size_t bangla_length = sizeof(u8"কি।॥") - 1;
	const size_t cyrillic_start = bangla_start + bangla_length;
	struct fplinux_text_run run;

	assert(!fplinux_text_shape_utf8(mixed, length, 16, &run));
	assert(fplinux_text_shape_utf8(mixed + bangla_start,
				       length - bangla_start, 16, &run));
	assert(run.length == bangla_length);
	check_glyphs(&run, danda_punctuation, 4, 33);
	fplinux_text_run_release(&run);
	assert(!fplinux_text_shape_utf8(mixed + cyrillic_start,
					length - cyrillic_start, 16, &run));
}

static void check_missing_glyph(void)
{
	const char text[] = u8"ক\u0984ষ";
	struct fplinux_text_run run;
	assert(fplinux_text_shape_utf8(text, strlen(text), 16, &run));
	assert(run.length == strlen(text));
	assert(run.count == 3);
	assert(run.glyphs[0].id == 25);
	assert(run.glyphs[1].id == 0);
	assert(run.glyphs[2].id == 54);
	struct ink ink = { 0 };
	assert(fplinux_text_bitmap(&run, run.glyphs[1].id, collect_ink, &ink));
	assert(ink.visible);
	fplinux_text_run_release(&run);
}

int main(void)
{
	check_bengali();
	check_script_boundaries();
	check_missing_glyph();
	assert(fplinux_text_size(14) == 10);
	assert(fplinux_text_size(15) == 11);
	assert(fplinux_text_size(17) == 12);
}
