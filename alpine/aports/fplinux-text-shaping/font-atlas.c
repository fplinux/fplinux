/* SPDX-License-Identifier: GPL-2.0-only */
/* fplinux-check: package-embedded */
#define _POSIX_C_SOURCE 200809L
#define _FILE_OFFSET_BITS 64

#include "font-atlas-format.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <ft2build.h>
#include FT_FREETYPE_H

static void store_u32(unsigned char *field, uint32_t value)
{
	field[0] = value & 0xff;
	field[1] = (value >> 8) & 0xff;
	field[2] = (value >> 16) & 0xff;
	field[3] = value >> 24;
}

static bool store_s32(unsigned char *field, int64_t value)
{
	if (value < INT32_MIN || value > INT32_MAX)
		return false;
	store_u32(field, (uint32_t)value);
	return true;
}

static bool write_bitmap(FILE *file, const FT_Bitmap *bitmap, uint32_t *offset)
{
	uint64_t bytes = (uint64_t)bitmap->width * bitmap->rows;
	int64_t pitch = bitmap->pitch;
	uint64_t row_bytes = pitch < 0 ? -pitch : pitch;

	if (!bytes)
		return true;
	if (bytes > UINT32_MAX - *offset || !bitmap->buffer ||
	    bitmap->pixel_mode != FT_PIXEL_MODE_GRAY ||
	    bitmap->num_grays != 256 || row_bytes < bitmap->width ||
	    row_bytes * bitmap->rows > PTRDIFF_MAX)
		return false;

	for (unsigned int row = 0; row < bitmap->rows; row++) {
		unsigned int source_row = pitch < 0 ? bitmap->rows - 1 - row :
						      row;
		const unsigned char *pixels =
			bitmap->buffer + source_row * row_bytes;

		if (fwrite(pixels, 1, bitmap->width, file) != bitmap->width)
			return false;
	}
	*offset += (uint32_t)bytes;
	return true;
}

static bool write_glyph(FILE *file, FT_Face face, uint32_t glyph,
			unsigned char *record, uint32_t *bitmap_offset)
{
	if (FT_Load_Glyph(face, glyph, FT_LOAD_DEFAULT))
		return false;

	FT_GlyphSlot slot = face->glyph;
	const FT_Glyph_Metrics *metrics = &slot->metrics;

	/* Extents use a Y-up coordinate system and descend from the top edge. */
	if (metrics->height < 0 || metrics->height > INT32_MAX ||
	    !store_s32(record + FPLINUX_ATLAS_ADVANCE, slot->advance.x) ||
	    !store_s32(record + FPLINUX_ATLAS_X_BEARING,
		       metrics->horiBearingX) ||
	    !store_s32(record + FPLINUX_ATLAS_Y_BEARING,
		       metrics->horiBearingY) ||
	    !store_s32(record + FPLINUX_ATLAS_EXTENTS_WIDTH, metrics->width) ||
	    !store_s32(record + FPLINUX_ATLAS_EXTENTS_HEIGHT, -metrics->height))
		return false;
	if (FT_Render_Glyph(slot, FT_RENDER_MODE_NORMAL) ||
	    !store_s32(record + FPLINUX_ATLAS_LEFT, slot->bitmap_left) ||
	    !store_s32(record + FPLINUX_ATLAS_TOP, slot->bitmap_top))
		return false;

	store_u32(record + FPLINUX_ATLAS_BITMAP_OFFSET, *bitmap_offset);
	store_u32(record + FPLINUX_ATLAS_WIDTH, slot->bitmap.width);
	store_u32(record + FPLINUX_ATLAS_ROWS, slot->bitmap.rows);
	return write_bitmap(file, &slot->bitmap, bitmap_offset);
}

static bool write_atlas(FILE *file, FT_Face face, const uint32_t *sizes,
			uint32_t strike_count)
{
	if (face->num_glyphs <= 0 || (uint64_t)face->num_glyphs > UINT32_MAX) {
		fputs("font-atlas: invalid glyph count\n", stderr);
		return false;
	}

	uint32_t glyph_count = face->num_glyphs;
	uint32_t glyph_offset = FPLINUX_ATLAS_HEADER_BYTES +
				strike_count * FPLINUX_ATLAS_STRIKE_BYTES;
	uint64_t records_bytes =
		glyph_offset + (uint64_t)strike_count * glyph_count *
				       FPLINUX_ATLAS_GLYPH_BYTES;

	if (records_bytes > UINT32_MAX || records_bytes > SIZE_MAX) {
		fputs("font-atlas: too many glyph records\n", stderr);
		return false;
	}

	unsigned char *records = malloc((size_t)records_bytes);
	bool ok = false;

	if (!records) {
		perror("font-atlas: allocate glyph records");
		return false;
	}

	/* Stream masks once and then fill the index and records at the front. */
	uint32_t bitmap_offset = records_bytes;

	if (fseeko(file, bitmap_offset, SEEK_SET)) {
		perror("font-atlas: seek to bitmap data");
		goto free_records;
	}

	memcpy(records, FPLINUX_ATLAS_MAGIC, sizeof(FPLINUX_ATLAS_MAGIC) - 1);
	store_u32(records + FPLINUX_ATLAS_GLYPH_COUNT, glyph_count);
	store_u32(records + FPLINUX_ATLAS_STRIKE_COUNT, strike_count);
	for (uint32_t strike = 0; strike < strike_count; strike++) {
		unsigned char *entry = records + FPLINUX_ATLAS_HEADER_BYTES +
				       strike * FPLINUX_ATLAS_STRIKE_BYTES;
		uint32_t size = sizes[strike];

		if (FT_Set_Pixel_Sizes(face, 0, size)) {
			fprintf(stderr, "font-atlas: cannot set size %u px\n",
				size);
			goto free_records;
		}
		store_u32(entry + FPLINUX_ATLAS_STRIKE_PPEM, size);
		store_u32(entry + FPLINUX_ATLAS_STRIKE_GLYPH_OFFSET,
			  glyph_offset);
		for (uint32_t glyph = 0; glyph < glyph_count; glyph++) {
			if (!write_glyph(file, face, glyph,
					 records + glyph_offset,
					 &bitmap_offset)) {
				fprintf(stderr,
					"font-atlas: cannot store glyph %u at %u px\n",
					glyph, size);
				goto free_records;
			}
			glyph_offset += FPLINUX_ATLAS_GLYPH_BYTES;
		}
	}

	if (fseeko(file, 0, SEEK_SET) ||
	    fwrite(records, 1, (size_t)records_bytes, file) != records_bytes)
		perror("font-atlas: write glyph records");
	else
		ok = true;

free_records:
	free(records);
	return ok;
}

static bool save_atlas(const char *path, FT_Face face, const uint32_t *sizes,
		       uint32_t strike_count)
{
	const char suffix[] = ".tmp.XXXXXX";
	size_t length = strlen(path);
	char *temporary = malloc(length + sizeof(suffix));
	bool ok = false;

	if (!temporary) {
		perror("font-atlas: allocate output path");
		return false;
	}
	memcpy(temporary, path, length);
	memcpy(temporary + length, suffix, sizeof(suffix));

	int fd = mkstemp(temporary);

	if (fd < 0) {
		perror(temporary);
		goto free_path;
	}

	FILE *file = fdopen(fd, "wb");

	if (!file) {
		perror(temporary);
		close(fd);
		goto remove_temporary;
	}
	ok = write_atlas(file, face, sizes, strike_count);
	if (fclose(file)) {
		perror(temporary);
		ok = false;
	}
	if (ok) {
		if (!rename(temporary, path))
			goto free_path;
		perror(path);
		ok = false;
	}

remove_temporary:
	unlink(temporary);
free_path:
	free(temporary);
	return ok;
}

int main(int argc, char **argv)
{
	if (argc < 4 || argc - 3 > FPLINUX_ATLAS_MAX_PPEM) {
		fputs("Usage: font-atlas FONT OUT SIZE [SIZE ...]\n", stderr);
		return 2;
	}

	uint32_t strike_count = argc - 3;
	uint32_t sizes[FPLINUX_ATLAS_MAX_PPEM];
	uint32_t previous = 0;

	for (uint32_t i = 0; i < strike_count; i++) {
		const char *arg = argv[i + 3];
		char *end;
		unsigned long size = strtoul(arg, &end, 10);

		if (*arg < '0' || *arg > '9' || *end || size <= previous ||
		    size > FPLINUX_ATLAS_MAX_PPEM) {
			fprintf(stderr,
				"font-atlas: expected increasing sizes from 1 to %d, got '%s'\n",
				FPLINUX_ATLAS_MAX_PPEM, arg);
			return 2;
		}
		sizes[i] = size;
		previous = size;
	}

	FT_Library library;
	FT_Face face;
	int status = 1;

	if (FT_Init_FreeType(&library)) {
		fputs("font-atlas: cannot initialize FreeType\n", stderr);
		return status;
	}
	if (FT_New_Face(library, argv[1], 0, &face)) {
		fprintf(stderr, "font-atlas: cannot open font '%s'\n", argv[1]);
		goto free_library;
	}
	if (save_atlas(argv[2], face, sizes, strike_count))
		status = 0;
	FT_Done_Face(face);
free_library:
	FT_Done_FreeType(library);
	return status;
}
