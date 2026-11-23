/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <fplinux/fplinux-text-shaping.h>
#include <lvgl/lvgl.h>

enum { WIDTH = 128, HEIGHT = 128 };

static uint16_t pixels[WIDTH * HEIGHT];
static uint16_t draw_buffer[WIDTH * 16];

static void flush(lv_display_t *display, const lv_area_t *area, uint8_t *map)
{
	size_t width = (size_t)(area->x2 - area->x1 + 1);

	for (int y = area->y1; y <= area->y2; ++y)
		memcpy(pixels + y * WIDTH + area->x1,
		       map + (size_t)(y - area->y1) * width * sizeof(uint16_t),
		       width * sizeof(uint16_t));
	lv_display_flush_ready(display);
}

static lv_obj_t *label(lv_obj_t *screen, int y, const char *text)
{
	lv_obj_t *obj = lv_label_create(screen);

	lv_obj_remove_style_all(obj);
	lv_obj_set_style_text_font(obj, LV_FONT_DEFAULT, LV_PART_MAIN);
	lv_obj_set_style_text_color(obj, lv_color_black(), LV_PART_MAIN);
	lv_obj_set_pos(obj, 4, y);
	lv_label_set_text(obj, text);
	return obj;
}

static int text_width(const char *text)
{
	lv_point_t size;
	lv_text_get_size(&size, text, LV_FONT_DEFAULT, 0, 0, LV_COORD_MAX,
			 LV_TEXT_FLAG_EXPAND);
	return size.x;
}

static unsigned int ink(int x, int y, int width, int height)
{
	unsigned int count = 0;

	for (int row = y; row < y + height; ++row)
		for (int col = x; col < x + width; ++col)
			count += pixels[row * WIDTH + col] != 0xffff;
	return count;
}

int main(void)
{
	lv_display_t *display;
	lv_obj_t *screen, *conjunct, *wrapped, *dotted, *compact, *tall;
	lv_point_t first, mark, after;
	struct fplinux_text_run run;
	const lv_font_t *font = LV_FONT_DEFAULT;
	lv_font_t title_font = *font;
	const unsigned int size = fplinux_text_size(font->line_height);
	static const char cluster[] = "কি";

	lv_init();
	assert(fplinux_text_shape_utf8(cluster, sizeof(cluster) - 1, size,
				       &run));
	assert(run.count == 2 &&
	       run.glyphs[0].cluster == run.glyphs[1].cluster);
	assert(text_width(cluster) == run.advance);
	assert(text_width("Aকি") == text_width("A") + run.advance);
	fplinux_text_run_release(&run);

	display = lv_display_create(WIDTH, HEIGHT);
	lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
	lv_display_set_buffers(display, draw_buffer, NULL, sizeof(draw_buffer),
			       LV_DISPLAY_RENDER_MODE_PARTIAL);
	lv_display_set_flush_cb(display, flush);
	screen = lv_display_get_screen_active(display);
	lv_obj_remove_style_all(screen);
	lv_obj_set_style_bg_color(screen, lv_color_white(), LV_PART_MAIN);
	lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, LV_PART_MAIN);

	conjunct = label(screen, 2, "কিA");
	wrapped = label(screen, 24, "কিক্ষ");
	lv_obj_set_width(wrapped, 1);
	dotted = label(screen, 60, "কি কৌবাংলা");
	lv_obj_set_size(dotted, text_width("কি..."), font->line_height);
	lv_label_set_long_mode(dotted, LV_LABEL_LONG_MODE_DOTS);
	label(screen, 90, "EN / বাংলা / RU");
	/* Match the compact title row, including its Latin/Cyrillic baseline. */
	title_font.line_height = 17;
	title_font.base_line = 3;
	compact = label(screen, 108, "স্তূপ");
	tall = label(screen, 108, "স্তূপ");
	lv_obj_set_style_text_font(compact, &title_font, LV_PART_MAIN);
	lv_obj_set_style_text_font(tall, &title_font, LV_PART_MAIN);
	lv_obj_set_size(compact, 48, 17);
	lv_obj_set_size(tall, 48, 20);
	lv_obj_set_x(tall, 60);
	lv_obj_update_layout(screen);

	lv_label_get_letter_pos(conjunct, 0, &first);
	lv_label_get_letter_pos(conjunct, 1, &mark);
	lv_label_get_letter_pos(conjunct, 2, &after);
	assert(first.x == mark.x && first.y == mark.y);
	assert(after.x == text_width(cluster));
	mark.x = after.x - 1;
	assert(lv_label_get_letter_on(conjunct, &mark, false) == 0);
	lv_label_get_letter_pos(wrapped, 1, &mark);
	lv_label_get_letter_pos(wrapped, 2, &after);
	assert(mark.y == 0 && after.y > mark.y);
	assert(!strcmp(lv_label_get_text(dotted), "কি..."));

	lv_refr_now(display);
	assert(ink(4, 2, text_width(cluster), 20) > 15);
	assert(ink(4, 60, text_width("কি..."), 20) >
	       ink(4, 2, text_width(cluster), 20));
	assert(ink(4, 108, 48, 17) > 15);
	for (int y = 108; y < HEIGHT; ++y)
		assert(!memcmp(pixels + y * WIDTH + 4, pixels + y * WIDTH + 60,
			       48 * sizeof(uint16_t)));
	puts("Bangla LVGL label: OK");
	lv_deinit();
	return 0;
}
