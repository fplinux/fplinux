/* SPDX-License-Identifier: GPL-2.0-only */
/* fplinux-check: package-embedded */
#define _POSIX_C_SOURCE 200809L
#include "fplinux-text-shaping.h"
#include "font-atlas-format.h"
#include "fplinux-utf8.h"

#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <hb-ot.h>

#ifndef FPLINUX_TEXT_FONT_DIR
#define FPLINUX_TEXT_FONT_DIR "/usr/share/fplinux/fonts"
#endif

struct mapped_file {
	const uint8_t *bytes;
	size_t size;
};

struct text_face;

struct fplinux_text_strike {
	const struct text_face *face;
	const uint8_t *glyphs;
	unsigned int pixels;
	hb_font_t *font;
};

struct text_face {
	uint32_t first;
	uint32_t last;
	hb_script_t script;
	const char *language;
	const char *basename;
	struct mapped_file ttf;
	struct mapped_file atlas;
	hb_face_t *font_face;
	struct fplinux_text_strike *strikes;
	uint32_t glyph_count;
	uint32_t strike_count;
};

#define FPLINUX_TEXT_FACE(first_cp, last_cp, hb_script, lang, name) \
	{ .first = first_cp,                                        \
	  .last = last_cp,                                          \
	  .script = hb_script,                                      \
	  .language = lang,                                         \
	  .basename = name },
static struct text_face faces[] = {
#include "font-faces.def"
};
#undef FPLINUX_TEXT_FACE

/* Face mappings and strike fonts stay alive and immutable after publication. */
static pthread_mutex_t font_mutex = PTHREAD_MUTEX_INITIALIZER;
static hb_font_funcs_t *strike_funcs;

static uint32_t read_u32(const uint8_t *bytes)
{
	return bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 |
	       (uint32_t)bytes[3] << 24;
}

static int32_t read_s32(const uint8_t *bytes)
{
	uint32_t value = read_u32(bytes);

	return value <= INT32_MAX ?
		       (int32_t)value :
		       (int32_t)((int64_t)value - (INT64_C(1) << 32));
}

static bool map_file(const struct text_face *face, const char *extension,
		     struct mapped_file *file)
{
	char path[PATH_MAX];
	int length = snprintf(path, sizeof(path), "%s/%s.%s",
			      FPLINUX_TEXT_FONT_DIR, face->basename, extension);
	if (length < 0 || (size_t)length >= sizeof(path))
		return false;

	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	struct stat status;
	void *bytes = MAP_FAILED;
	if (!fstat(fd, &status) && S_ISREG(status.st_mode) &&
	    status.st_size > 0 && (uintmax_t)status.st_size <= UINT_MAX)
		bytes = mmap(NULL, (size_t)status.st_size, PROT_READ,
			     MAP_PRIVATE, fd, 0);
	close(fd);
	if (bytes == MAP_FAILED)
		return false;

	*file = (struct mapped_file){ .bytes = bytes,
				      .size = (size_t)status.st_size };
	return true;
}

static void unmap_file(struct mapped_file *file)
{
	if (file->bytes)
		munmap((void *)file->bytes, file->size);
	*file = (struct mapped_file){ 0 };
}

static void release_face(struct text_face *face)
{
	for (uint32_t i = 0; i < face->strike_count; ++i) {
		if (face->strikes[i].font)
			hb_font_destroy(face->strikes[i].font);
	}
	free(face->strikes);
	face->strikes = NULL;
	face->strike_count = 0;
	if (face->font_face)
		hb_face_destroy(face->font_face);
	face->font_face = NULL;
	unmap_file(&face->atlas);
	unmap_file(&face->ttf);
}

static void cleanup_fonts(void)
{
	for (size_t i = 0; i < sizeof(faces) / sizeof(faces[0]); ++i)
		release_face(&faces[i]);
	hb_font_funcs_destroy(strike_funcs);
}

static bool load_strikes(struct text_face *face)
{
	const uint8_t *bytes = face->atlas.bytes;
	size_t size = face->atlas.size;
	if (size < FPLINUX_ATLAS_HEADER_BYTES ||
	    memcmp(bytes, FPLINUX_ATLAS_MAGIC, sizeof(FPLINUX_ATLAS_MAGIC) - 1))
		return false;

	uint32_t glyph_count = read_u32(bytes + FPLINUX_ATLAS_GLYPH_COUNT);
	uint32_t strike_count = read_u32(bytes + FPLINUX_ATLAS_STRIKE_COUNT);
	if (!glyph_count ||
	    glyph_count != hb_face_get_glyph_count(face->font_face) ||
	    !strike_count || strike_count > FPLINUX_ATLAS_MAX_PPEM ||
	    strike_count > (size - FPLINUX_ATLAS_HEADER_BYTES) /
				   FPLINUX_ATLAS_STRIKE_BYTES)
		return false;

	face->strikes = calloc(strike_count, sizeof(*face->strikes));
	if (!face->strikes)
		return false;
	face->strike_count = strike_count;
	face->glyph_count = glyph_count;
	const uint8_t *entry = bytes + FPLINUX_ATLAS_HEADER_BYTES;
	for (uint32_t i = 0; i < strike_count; ++i) {
		uint32_t pixels = read_u32(entry + FPLINUX_ATLAS_STRIKE_PPEM);
		uint32_t offset =
			read_u32(entry + FPLINUX_ATLAS_STRIKE_GLYPH_OFFSET);
		if (!pixels || pixels > FPLINUX_ATLAS_MAX_PPEM ||
		    offset > size ||
		    glyph_count > (size - offset) / FPLINUX_ATLAS_GLYPH_BYTES)
			return false;
		face->strikes[i] = (struct fplinux_text_strike){
			.face = face,
			.glyphs = bytes + offset,
			.pixels = pixels,
		};
		entry += FPLINUX_ATLAS_STRIKE_BYTES;
	}
	return true;
}

static bool load_face(struct text_face *face)
{
	if (!map_file(face, "ttf", &face->ttf) ||
	    !map_file(face, "atlas", &face->atlas))
		goto failed;
	hb_blob_t *blob = hb_blob_create_or_fail((const char *)face->ttf.bytes,
						 (unsigned int)face->ttf.size,
						 HB_MEMORY_MODE_READONLY, NULL,
						 NULL);
	if (!blob)
		goto failed;
	face->font_face = hb_face_create(blob, 0);
	hb_blob_destroy(blob);
	if (!load_strikes(face))
		goto failed;
	return true;

failed:
	release_face(face);
	return false;
}

static const uint8_t *glyph_record(const struct fplinux_text_strike *strike,
				   uint32_t id)
{
	if (id >= strike->face->glyph_count)
		return NULL;
	return strike->glyphs + id * (size_t)FPLINUX_ATLAS_GLYPH_BYTES;
}

static hb_position_t strike_advance(hb_font_t *font, void *font_data,
				    hb_codepoint_t id, void *user_data)
{
	(void)font;
	(void)user_data;
	const uint8_t *glyph = glyph_record(font_data, id);

	return glyph ? read_s32(glyph + FPLINUX_ATLAS_ADVANCE) : 0;
}

static hb_bool_t strike_extents(hb_font_t *font, void *font_data,
				hb_codepoint_t id, hb_glyph_extents_t *extents,
				void *user_data)
{
	(void)font;
	(void)user_data;
	const uint8_t *glyph = glyph_record(font_data, id);
	if (!glyph)
		return false;
	*extents = (hb_glyph_extents_t){
		.x_bearing = read_s32(glyph + FPLINUX_ATLAS_X_BEARING),
		.y_bearing = read_s32(glyph + FPLINUX_ATLAS_Y_BEARING),
		.width = read_s32(glyph + FPLINUX_ATLAS_EXTENTS_WIDTH),
		.height = read_s32(glyph + FPLINUX_ATLAS_EXTENTS_HEIGHT),
	};
	return true;
}

static bool prepare_strike_funcs_locked(void)
{
	if (strike_funcs)
		return true;
	hb_font_funcs_t *funcs = hb_font_funcs_create();
	if (hb_font_funcs_is_immutable(funcs) || atexit(cleanup_fonts)) {
		hb_font_funcs_destroy(funcs);
		return false;
	}
	hb_font_funcs_set_glyph_h_advance_func(funcs, strike_advance, NULL,
					       NULL);
	hb_font_funcs_set_glyph_extents_func(funcs, strike_extents, NULL, NULL);
	hb_font_funcs_make_immutable(funcs);
	strike_funcs = funcs;
	return true;
}

static struct fplinux_text_strike *nearest_strike(struct text_face *face,
						  unsigned int pixels)
{
	struct fplinux_text_strike *nearest = NULL;
	unsigned int best = UINT_MAX;
	for (uint32_t i = 0; i < face->strike_count; ++i) {
		struct fplinux_text_strike *strike = &face->strikes[i];
		unsigned int size = strike->pixels;
		unsigned int distance = size > pixels ? size - pixels :
							pixels - size;
		if (!nearest || distance < best ||
		    (distance == best && size < nearest->pixels)) {
			nearest = strike;
			best = distance;
		}
	}
	return nearest;
}

static struct fplinux_text_strike *prepare_strike_locked(struct text_face *face,
							 unsigned int pixels)
{
	if (!prepare_strike_funcs_locked() ||
	    (!face->font_face && !load_face(face)))
		return NULL;
	struct fplinux_text_strike *strike = nearest_strike(face, pixels);
	if (strike->font)
		return strike;

	hb_font_t *parent = hb_font_create(face->font_face);
	if (hb_font_is_immutable(parent)) {
		hb_font_destroy(parent);
		return NULL;
	}
	unsigned int size = strike->pixels;
	int scale = (int)(size * 64);
	hb_ot_font_set_funcs(parent);
	hb_font_set_scale(parent, scale, scale);
	hb_font_set_ppem(parent, size, size);
	hb_font_make_immutable(parent);
	hb_font_t *font = hb_font_create_sub_font(parent);
	hb_font_destroy(parent);
	if (hb_font_is_immutable(font)) {
		hb_font_destroy(font);
		return NULL;
	}
	hb_font_set_funcs(font, strike_funcs, strike, NULL);
	hb_font_make_immutable(font);
	strike->font = font;
	return strike;
}

static bool is_danda(uint32_t codepoint)
{
	return codepoint == 0x0964 || codepoint == 0x0965;
}

static bool is_join_control(uint32_t codepoint)
{
	return codepoint == 0x200c || codepoint == 0x200d;
}

static struct text_face *script_face(uint32_t codepoint)
{
	for (size_t i = 0; i < sizeof(faces) / sizeof(faces[0]); ++i) {
		if (codepoint >= faces[i].first && codepoint <= faces[i].last)
			return &faces[i];
	}
	return NULL;
}

bool fplinux_text_is_shaped(uint32_t codepoint)
{
	return is_danda(codepoint) || script_face(codepoint);
}

bool fplinux_text_is_run_char(uint32_t codepoint)
{
	return fplinux_text_is_shaped(codepoint) || is_join_control(codepoint);
}

unsigned int fplinux_text_size(unsigned int line_height)
{
	uint64_t pixels = (uint64_t)line_height * 3 / 4;

	if (pixels > FPLINUX_ATLAS_MAX_PPEM)
		return FPLINUX_ATLAS_MAX_PPEM;
	return pixels ? (unsigned int)pixels : 1;
}

unsigned int fplinux_text_baseline(unsigned int line_height,
				   unsigned int baseline)
{
	unsigned int pixels = fplinux_text_size(line_height);
	unsigned int descent = (pixels + 2) / 3;

	if (pixels >= 9 && pixels <= 11)
		descent = 3;
	else if (pixels >= 12 && pixels <= 15)
		descent = 5;

	unsigned int limit = line_height > descent ? line_height - descent : 0;

	return baseline < limit ? baseline : limit;
}

static bool round_position(int64_t fixed, int *pixels)
{
	/* Round 26.6 positions before narrowing, including negative offsets. */
	int64_t rounded = (fixed + (fixed < 0 ? -32 : 32)) / 64;

	if (rounded < INT_MIN || rounded > INT_MAX)
		return false;
	*pixels = (int)rounded;
	return true;
}

static bool read_run(hb_buffer_t *buffer, size_t length,
		     const struct fplinux_text_strike *strike,
		     struct fplinux_text_run *run)
{
	unsigned int count;
	const hb_glyph_info_t *info = hb_buffer_get_glyph_infos(buffer, &count);
	const hb_glyph_position_t *pos =
		hb_buffer_get_glyph_positions(buffer, NULL);
	if (!count || !pos || !hb_buffer_allocation_successful(buffer))
		return false;

	struct fplinux_text_glyph *glyphs = calloc(count, sizeof(*glyphs));
	if (!glyphs)
		return false;
	int64_t pen = 0;
	for (unsigned int i = 0; i < count; ++i) {
		if (info[i].codepoint >= strike->face->glyph_count ||
		    info[i].cluster >= length ||
		    !round_position(pen, &glyphs[i].pen) ||
		    !round_position(pen + pos[i].x_offset, &glyphs[i].x) ||
		    !round_position(pos[i].y_offset, &glyphs[i].y))
			goto free_glyphs;
		glyphs[i].id = info[i].codepoint;
		glyphs[i].cluster = info[i].cluster;
		glyphs[i].unsafe = hb_glyph_info_get_glyph_flags(&info[i]) &
				   HB_GLYPH_FLAG_UNSAFE_TO_BREAK;
		pen += pos[i].x_advance;
	}
	int advance;
	if (!round_position(pen, &advance))
		goto free_glyphs;
	*run = (struct fplinux_text_run){
		.glyphs = glyphs,
		.count = count,
		.length = length,
		.advance = advance,
		.strike = strike,
	};
	return true;

free_glyphs:
	free(glyphs);
	return false;
}

static bool next_codepoint(const void *text, size_t length, bool utf16,
			   size_t *offset, uint32_t *codepoint)
{
	if (*offset == length)
		return false;
	if (!utf16) {
		const unsigned char *bytes = text;
		const unsigned char *cursor = bytes + *offset;
		if (!fplinux_utf8_next(&cursor, bytes + length, codepoint))
			return false;
		*offset = (size_t)(cursor - bytes);
		return true;
	}

	const uint16_t *units = text;
	size_t cursor = *offset;
	uint32_t first = units[cursor++];
	if (first >= 0xd800 && first <= 0xdbff && cursor < length) {
		uint32_t second = units[cursor];
		if (second >= 0xdc00 && second <= 0xdfff) {
			first = 0x10000 + ((first - 0xd800) << 10) +
				(second - 0xdc00);
			++cursor;
		}
	}
	*offset = cursor;
	*codepoint = first;
	return true;
}

static struct text_face *find_run(const void *text, size_t length, bool utf16,
				  size_t *end)
{
	struct text_face *face = NULL;
	size_t offset = 0;
	uint32_t codepoint;
	while (next_codepoint(text, length, utf16, &offset, &codepoint)) {
		if (!is_danda(codepoint) &&
		    !(*end && is_join_control(codepoint))) {
			struct text_face *current = script_face(codepoint);
			if (!current || (face && face != current))
				break;
			face = current;
		}
		*end = offset;
	}
	/* Danda without neighboring script characters keeps the Bengali face. */
	return face ? face : &faces[0];
}

static bool shape_run(const void *text, size_t length, bool utf16,
		      unsigned int pixels, struct fplinux_text_run *run)
{
	if (!run)
		return false;
	*run = (struct fplinux_text_run){ 0 };
	if (!pixels || pixels > FPLINUX_ATLAS_MAX_PPEM || length > INT_MAX ||
	    (!text && length))
		return false;
	if (!length)
		return true;

	size_t end = 0;
	struct text_face *face = find_run(text, length, utf16, &end);
	if (!end)
		return false;
	pthread_mutex_lock(&font_mutex);
	const struct fplinux_text_strike *strike =
		prepare_strike_locked(face, pixels);
	pthread_mutex_unlock(&font_mutex);
	if (!strike)
		return false;

	hb_buffer_t *buffer = hb_buffer_create();
	hb_buffer_set_direction(buffer, HB_DIRECTION_LTR);
	hb_buffer_set_script(buffer, face->script);
	hb_buffer_set_language(buffer,
			       hb_language_from_string(face->language, -1));
	if (utf16)
		hb_buffer_add_utf16(buffer, text, (int)end, 0, (int)end);
	else
		hb_buffer_add_utf8(buffer, text, (int)end, 0, (int)end);

	bool success = hb_buffer_allocation_successful(buffer) &&
		       hb_shape_full(strike->font, buffer, NULL, 0, NULL) &&
		       read_run(buffer, end, strike, run);
	hb_buffer_destroy(buffer);
	return success;
}

bool fplinux_text_shape_utf8(const char *text, size_t length,
			     unsigned int pixels, struct fplinux_text_run *run)
{
	return shape_run(text, length, false, pixels, run);
}

bool fplinux_text_shape_utf16(const uint16_t *text, size_t length,
			      unsigned int pixels, struct fplinux_text_run *run)
{
	return shape_run(text, length, true, pixels, run);
}

void fplinux_text_run_release(struct fplinux_text_run *run)
{
	free(run->glyphs);
	*run = (struct fplinux_text_run){ 0 };
}

bool fplinux_text_bitmap(const struct fplinux_text_run *run, uint32_t id,
			 fplinux_text_bitmap_fn consume, void *context)
{
	if (!run || !run->strike || !consume)
		return false;
	const uint8_t *glyph = glyph_record(run->strike, id);
	if (!glyph)
		return false;
	const struct mapped_file *atlas = &run->strike->face->atlas;
	uint32_t offset = read_u32(glyph + FPLINUX_ATLAS_BITMAP_OFFSET);
	uint32_t width = read_u32(glyph + FPLINUX_ATLAS_WIDTH);
	uint32_t rows = read_u32(glyph + FPLINUX_ATLAS_ROWS);
	if (offset > atlas->size ||
	    (rows && width > (atlas->size - offset) / rows))
		return false;
	const struct fplinux_text_bitmap bitmap = {
		.pixels = atlas->bytes + offset,
		.stride = width,
		.width = width,
		.rows = rows,
		.left = read_s32(glyph + FPLINUX_ATLAS_LEFT),
		.top = read_s32(glyph + FPLINUX_ATLAS_TOP),
	};
	consume(&bitmap, context);
	return true;
}
