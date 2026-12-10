/* SPDX-License-Identifier: GPL-2.0-only */
#include "fplinux-ui-screen.h"
#include "fplinux-ui.h"
#include "ui-form-flow.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct flow_application {
	struct fplinux_ui *ui;
	struct fplinux_ui_screen *form;
	bool closed;
};

struct custom_state {
	struct fplinux_ui_screen *form;
	size_t item;
	int tag;
	uint32_t colour;
	unsigned int paints;
	unsigned int shows;
	unsigned int hides;
	int paint_width;
	int paint_height;
	bool pending;
	bool visible;
};

static lv_obj_t *label_named(lv_obj_t *object, const char *text)
{
	if (lv_obj_check_type(object, &lv_label_class) &&
	    !strcmp(lv_label_get_text(object), text))
		return object;
	for (uint32_t i = 0; i < lv_obj_get_child_count(object); ++i) {
		lv_obj_t *found =
			label_named(lv_obj_get_child(object, i), text);

		if (found)
			return found;
	}
	return NULL;
}

static lv_obj_t *image_named(lv_obj_t *object)
{
	if (lv_obj_check_type(object, &lv_image_class))
		return object;
	for (uint32_t i = 0; i < lv_obj_get_child_count(object); ++i) {
		lv_obj_t *found = image_named(lv_obj_get_child(object, i));

		if (found)
			return found;
	}
	return NULL;
}

/* The actual composed frame at the image's right/bottom content edge. */
static void assert_composed_edge(lv_obj_t *root, lv_obj_t *image)
{
	lv_area_t root_area;
	lv_area_t image_area;
	lv_draw_buf_t *frame;
	uint8_t *pixel;

	lv_obj_get_coords(root, &root_area);
	lv_obj_get_coords(image, &image_area);
	frame = lv_snapshot_take(root, LV_COLOR_FORMAT_RGB888);
	assert(frame);
	pixel = lv_draw_buf_goto_xy(frame, image_area.x2 - root_area.x1,
				    image_area.y2 - root_area.y1);
	assert(pixel);
	/* LVGL RGB888 stores blue, green, red; the edge sentinel is blue. */
	assert(pixel[0] >= 0xd0 && pixel[1] <= 0x20 && pixel[2] <= 0x20);
	lv_draw_buf_destroy(frame);
}

static void custom_insets(struct fplinux_ui_screen *form, int *margin,
			  int *border, int *gap)
{
	assert(fplinux_ui_form_item_insets(form, margin, border, gap));
}

static lv_area_t area_of(lv_obj_t *root, const char *text)
{
	lv_obj_t *label = label_named(root, text);
	lv_area_t area = { -1, -1, -1, -1 };

	if (label)
		lv_obj_get_coords(label, &area);
	return area;
}

static lv_obj_t *text_label(lv_obj_t *root, const char *text)
{
	lv_obj_t *label = label_named(root, text);

	assert(label);
	return label;
}

static int32_t line_height_of(lv_obj_t *root, const char *text)
{
	return lv_font_get_line_height(
		lv_obj_get_style_text_font(text_label(root, text), 0));
}

static const struct fplinux_ui_metrics *metrics_of(struct fplinux_ui *ui)
{
	const struct fplinux_ui_metrics *metrics = fplinux_ui_metrics(ui);

	assert(metrics);
	return metrics;
}

static void custom_paint(struct fplinux_ui *ui, struct fplinux_ui_screen *form,
			 size_t item, int tag, int width, int height,
			 void *context);
static void custom_visibility(struct fplinux_ui *ui,
			      struct fplinux_ui_screen *form, size_t item,
			      int tag, bool visible, void *context);
static void settle_custom_image(struct custom_state *state);

/* A fresh flow form is the active screen; its layout is up to date. */
static struct fplinux_ui_screen *show_flow_form(struct fplinux_ui *ui,
						const char *title)
{
	struct fplinux_ui_screen *form = fplinux_ui_form_new(ui, title);

	assert(form && fplinux_ui_form_set_flow(form, true));
	assert(fplinux_ui_replace(ui, form));
	lv_obj_update_layout(fplinux_ui_screen(ui));
	return form;
}

static size_t flow_string(struct fplinux_ui_screen *form, const char *text,
			  unsigned int layout)
{
	size_t index = fplinux_ui_form_append_string(form, NULL, text);

	assert(index != SIZE_MAX);
	assert(fplinux_ui_form_set_item_layout(form, index, layout));
	return index;
}

/*
 * The phone page proof needs 24 distinct rows. Plain unlabelled Strings are
 * inline by policy and coalesce into a few rows; an explicit NEWLINE_AFTER on
 * each makes the body overflow the 320 px screen.
 */
static int page_rows_span(struct fplinux_ui *ui, bool separate, int *line)
{
	struct fplinux_ui_screen *form = fplinux_ui_form_new(ui, "Page rows");
	lv_obj_t *root;
	lv_area_t first;
	lv_area_t last;

	assert(form && fplinux_ui_form_set_flow(form, true));
	for (int i = 0; i < 24; ++i) {
		char text[32];
		unsigned int layout = FPLINUX_UI_ITEM_INLINE;

		assert(snprintf(text, sizeof(text), "page row %d", i) <
		       (int)sizeof(text));
		if (separate)
			layout |= FPLINUX_UI_ITEM_NEWLINE_AFTER;
		flow_string(form, text, layout);
	}
	assert(fplinux_ui_replace(ui, form));
	root = fplinux_ui_screen(ui);
	lv_obj_update_layout(root);
	first = area_of(root, "page row 0");
	last = area_of(root, "page row 23");
	*line = line_height_of(root, "page row 0");
	return last.y1 - first.y1;
}

static void check_page_rows_overflow(struct fplinux_ui *ui)
{
	int separate_line;
	int coalesced_line;
	int separate;
	int coalesced;

	separate = page_rows_span(ui, true, &separate_line);
	coalesced = page_rows_span(ui, false, &coalesced_line);
	assert(separate == 23 * separate_line);
	assert(separate > 320);
	assert(coalesced < 320);
	assert(coalesced < separate);
	(void)coalesced_line;
}

/*
 * A boundary newline is the row break to the neighbour, not an extra empty
 * line. Interior newlines and a lone newline item keep their own lines.
 */
static void check_newlines(struct fplinux_ui *ui)
{
	struct fplinux_ui_screen *form;
	lv_obj_t *root;
	lv_area_t first;
	lv_area_t second;
	int line;

	/* A lone first newline is one empty line, not LVGL's two. */
	form = show_flow_form(ui, "Newline empty");
	root = fplinux_ui_screen(ui);
	flow_string(form, "\n", FPLINUX_UI_ITEM_INLINE);
	flow_string(form, "B", FPLINUX_UI_ITEM_INLINE);
	lv_obj_update_layout(root);
	line = line_height_of(root, "B");
	assert(lv_obj_get_height(text_label(root, " ")) == line);
	assert(area_of(root, "B").y1 - area_of(root, " ").y1 == line);

	/* A break-only row between two items is only their one break. */
	form = show_flow_form(ui, "Newline middle");
	root = fplinux_ui_screen(ui);
	flow_string(form, "A", FPLINUX_UI_ITEM_INLINE);
	flow_string(form, "\n", FPLINUX_UI_ITEM_INLINE);
	flow_string(form, "B", FPLINUX_UI_ITEM_INLINE);
	lv_obj_update_layout(root);
	line = line_height_of(root, "A");
	assert(label_named(root, " ") == NULL);
	assert(lv_obj_get_height(text_label(root, "A")) == line);
	assert(lv_obj_get_height(text_label(root, "B")) == line);
	assert(area_of(root, "B").y1 - area_of(root, "A").y1 == line);
	assert(!strcmp(fplinux_ui_form_get_text(form, 1), "\n"));

	/* Two newlines between the rows keep one intentional blank line. */
	form = show_flow_form(ui, "Newline multiple middle");
	root = fplinux_ui_screen(ui);
	flow_string(form, "A", FPLINUX_UI_ITEM_INLINE);
	flow_string(form, "\n\n", FPLINUX_UI_ITEM_INLINE);
	flow_string(form, "B", FPLINUX_UI_ITEM_INLINE);
	lv_obj_update_layout(root);
	line = line_height_of(root, "A");
	assert(lv_obj_get_height(text_label(root, " ")) == line);
	assert(area_of(root, "B").y1 - area_of(root, "A").y1 ==
	       2 * line + metrics_of(ui)->spacing);
	assert(!strcmp(fplinux_ui_form_get_text(form, 1), "\n\n"));

	/* Two split break-only items are the same two breaks as one item. */
	form = show_flow_form(ui, "Newline split middle");
	root = fplinux_ui_screen(ui);
	flow_string(form, "A", FPLINUX_UI_ITEM_INLINE);
	flow_string(form, "\n", FPLINUX_UI_ITEM_INLINE);
	flow_string(form, "\n", FPLINUX_UI_ITEM_INLINE);
	flow_string(form, "B", FPLINUX_UI_ITEM_INLINE);
	lv_obj_update_layout(root);
	line = line_height_of(root, "A");
	assert(lv_obj_get_height(text_label(root, " ")) == line);
	assert(area_of(root, "B").y1 - area_of(root, "A").y1 ==
	       2 * line + metrics_of(ui)->spacing);
	assert(!strcmp(fplinux_ui_form_get_text(form, 1), "\n"));
	assert(!strcmp(fplinux_ui_form_get_text(form, 2), "\n"));

	/* A trailing newline is one break to the next row. */
	form = show_flow_form(ui, "Newline trailing");
	root = fplinux_ui_screen(ui);
	flow_string(form, "A\n", FPLINUX_UI_ITEM_INLINE);
	flow_string(form, "B", FPLINUX_UI_ITEM_INLINE);
	lv_obj_update_layout(root);
	line = line_height_of(root, "A");
	assert(!label_named(root, "A\n"));
	assert(lv_obj_get_height(text_label(root, "A")) == line);
	assert(area_of(root, "B").y1 - area_of(root, "A").y1 == line);

	/* A leading newline is the one break from the previous row. */
	form = show_flow_form(ui, "Newline leading");
	root = fplinux_ui_screen(ui);
	flow_string(form, "A", FPLINUX_UI_ITEM_INLINE);
	flow_string(form, "\nB", FPLINUX_UI_ITEM_INLINE);
	lv_obj_update_layout(root);
	line = line_height_of(root, "A");
	first = area_of(root, "A");
	second = area_of(root, "B");
	assert(!label_named(root, "\nB"));
	assert(lv_obj_get_height(text_label(root, "B")) == line);
	assert(second.y1 - first.y1 == line + metrics_of(ui)->spacing);

	/* Newlines at both boundaries are two breaks. */
	form = show_flow_form(ui, "Newline both");
	root = fplinux_ui_screen(ui);
	flow_string(form, "A\n", FPLINUX_UI_ITEM_INLINE);
	flow_string(form, "\nB", FPLINUX_UI_ITEM_INLINE);
	lv_obj_update_layout(root);
	line = line_height_of(root, "\nB");
	assert(lv_obj_get_height(text_label(root, "\nB")) == 2 * line);
	assert(area_of(root, "\nB").y1 - area_of(root, "A").y1 ==
	       line + metrics_of(ui)->spacing);

	/* An interior empty line stays, only the boundary one is consumed. */
	form = show_flow_form(ui, "Newline interior");
	root = fplinux_ui_screen(ui);
	flow_string(form, "M\n\n", FPLINUX_UI_ITEM_INLINE);
	flow_string(form, "N", FPLINUX_UI_ITEM_INLINE);
	lv_obj_update_layout(root);
	line = line_height_of(root, "N");
	assert(lv_obj_get_height(text_label(root, "M\n")) == 2 * line);
	assert(area_of(root, "N").y1 - area_of(root, "M\n").y1 == 2 * line);

	/* A leading newline on the first item keeps its empty first line. */
	form = show_flow_form(ui, "Newline first");
	root = fplinux_ui_screen(ui);
	flow_string(form, "\nQ", FPLINUX_UI_ITEM_INLINE);
	flow_string(form, "R", FPLINUX_UI_ITEM_INLINE);
	lv_obj_update_layout(root);
	line = line_height_of(root, "R");
	assert(lv_obj_get_height(text_label(root, "\nQ")) == 2 * line);
	assert(area_of(root, "R").y1 - area_of(root, "\nQ").y1 == 2 * line);

	/* A layout newline and a text newline are still one break. */
	form = show_flow_form(ui, "Newline explicit");
	root = fplinux_ui_screen(ui);
	{
		size_t flag = fplinux_ui_form_append_string(form, NULL, "F\n");

		assert(flag != SIZE_MAX);
		assert(fplinux_ui_form_set_item_layout(
			form, flag,
			FPLINUX_UI_ITEM_INLINE |
				FPLINUX_UI_ITEM_NEWLINE_AFTER));
	}
	flow_string(form, "G", FPLINUX_UI_ITEM_INLINE);
	lv_obj_update_layout(root);
	line = line_height_of(root, "F");
	assert(area_of(root, "G").y1 - area_of(root, "F").y1 == line);
	assert(!strcmp(fplinux_ui_form_get_text(form, 0), "F\n"));
}

/* Turning flow off shows the raw text again and restores control insets. */
static void check_flow_off(struct fplinux_ui *ui)
{
	static const char *const choices[] = { "One", "Two" };
	struct fplinux_ui_screen *form = fplinux_ui_form_new(ui, "Toggle");
	lv_obj_t *root;
	lv_obj_t *label;
	lv_obj_t *box;
	size_t first;
	int margin;
	int border;
	int gap;
	int line;

	assert(form && fplinux_ui_form_set_flow(form, true));
	first = flow_string(form, "A\n", FPLINUX_UI_ITEM_INLINE);
	flow_string(form, "B", FPLINUX_UI_ITEM_INLINE);
	assert(fplinux_ui_form_append_choice(form, "Choice",
					     FPLINUX_UI_CHOICE_EXCLUSIVE,
					     choices, 2) != SIZE_MAX);
	assert(fplinux_ui_replace(ui, form));
	root = fplinux_ui_screen(ui);
	lv_obj_update_layout(root);
	line = line_height_of(root, "A");
	assert(!strcmp(fplinux_ui_form_get_text(form, first), "A\n"));
	/* Flow consumed the boundary newline for the existing row. */
	assert(label_named(root, "A\n") == NULL);
	custom_insets(form, &margin, &border, &gap);
	label = label_named(root, "Choice");
	assert(label);
	box = lv_obj_get_parent(label);
	assert(lv_obj_get_style_pad_left(box, 0) == 0);
	assert(lv_obj_get_style_pad_right(box, 0) == 0);
	assert(lv_obj_get_style_pad_left(label, 0) == margin);
	assert(lv_obj_get_style_pad_right(label, 0) == margin);

	assert(fplinux_ui_form_set_flow(form, false));
	lv_obj_update_layout(root);
	/* The same item now shows its full raw text and keeps its model text. */
	assert(lv_obj_get_height(text_label(root, "A\n")) == 2 * line);
	assert(!strcmp(fplinux_ui_form_get_text(form, first), "A\n"));
	label = label_named(root, "Choice");
	assert(label);
	box = lv_obj_get_parent(label);
	assert(lv_obj_get_style_pad_left(box, 0) == 0);
	assert(lv_obj_get_style_pad_right(box, 0) == 0);
	assert(lv_obj_get_style_pad_left(label, 0) == margin);
	assert(lv_obj_get_style_pad_right(label, 0) == margin);
	(void)border;
	(void)gap;
}

/*
 * A label that really wraps at the locked width reduces the granted
 * content height. The oracle is the actual rendered label height before and
 * after the width lock, not the production label-size query alone.
 */
static void check_custom_label_wrap(struct fplinux_ui *ui)
{
	static const char label[] =
		"custom label that must wrap at the locked width";
	struct fplinux_ui_screen *form = fplinux_ui_form_new(ui, "Wrap");
	struct custom_state custom = { .tag = 303, .colour = 0x07e0 };
	lv_obj_t *root;
	int margin;
	int border;
	int gap;
	int query_width;
	int query_height;
	int before_height;
	int after_height;
	int line;
	lv_obj_t *text;
	lv_obj_t *box;

	assert(form && fplinux_ui_form_set_flow(form, true));
	custom.form = form;
	custom.item = fplinux_ui_form_append_custom(form, label, custom.tag,
						    FPLINUX_UI_ITEM_ALIGN_LEFT,
						    40, 20, custom_paint,
						    custom_visibility, &custom);
	assert(custom.item != SIZE_MAX);
	assert(fplinux_ui_replace(ui, form));
	root = fplinux_ui_screen(ui);
	lv_obj_update_layout(root);
	assert(custom.visible && custom.pending);
	settle_custom_image(&custom);
	text = label_named(root, label);
	assert(text);
	line = lv_font_get_line_height(lv_obj_get_style_text_font(text, 0));
	before_height = lv_obj_get_height(text);
	assert(before_height >= line);

	/* The width lock changes the actual rendered label geometry. */
	assert(fplinux_ui_form_set_custom_locked_size(form, custom.item,
						      custom.tag, 120, 90));
	lv_obj_update_layout(root);
	after_height = lv_obj_get_height(text);
	assert(after_height > before_height);
	assert(after_height > line);
	custom_insets(form, &margin, &border, &gap);
	assert(fplinux_ui_form_get_custom_label_size(
		form, custom.item, custom.tag, 120 - 2 * margin, &query_width,
		&query_height));
	assert(query_height == after_height);
	box = lv_obj_get_parent(text);
	assert(box);
	assert(lv_obj_get_height(box) == 90);
	assert(custom.pending);
	settle_custom_image(&custom);
	assert(custom.paint_width == 120 - 2 * margin - 2 * border);
	assert(custom.paint_height == 90 - after_height - gap - 2 * border);
	(void)query_width;
}

/*
 * A row that the alert partly covers stays visible. The alert margins and
 * the row content inset leave a real visible strip; both are asserted from
 * the composed objects, not from a relative height.
 */
static void check_alert_visibility(struct fplinux_ui *ui)
{
	struct fplinux_ui_screen *form = fplinux_ui_form_new(ui, "Alert");
	struct custom_state custom = { .tag = 404, .colour = 0xf800 };
	struct fplinux_ui_screen *alert;
	lv_obj_t *form_root;
	lv_obj_t *alert_root;
	lv_obj_t *alert_box;
	lv_obj_t *label;
	lv_obj_t *frame;
	lv_obj_t *image;
	lv_area_t box_area;
	lv_area_t frame_area;
	unsigned int hides;

	assert(form && fplinux_ui_form_set_flow(form, true));
	custom.form = form;
	custom.item = fplinux_ui_form_append_custom(form, "Tall", custom.tag,
						    FPLINUX_UI_ITEM_ALIGN_LEFT,
						    40, 400, custom_paint,
						    custom_visibility, &custom);
	assert(custom.item != SIZE_MAX);
	assert(fplinux_ui_replace(ui, form));
	form_root = fplinux_ui_screen(ui);
	lv_obj_update_layout(form_root);
	assert(custom.visible && custom.pending);
	settle_custom_image(&custom);

	hides = custom.hides;
	alert = fplinux_ui_alert_new(ui, FPLINUX_UI_ALERT_INFO, "Note",
				     "message", 0);
	assert(alert);
	assert(fplinux_ui_push(ui, alert));
	alert_root = fplinux_ui_screen(ui);
	lv_obj_update_layout(alert_root);
	label = label_named(alert_root, "message");
	assert(label);
	alert_box = label;
	while (alert_box && lv_obj_get_parent(alert_box) != alert_root)
		alert_box = lv_obj_get_parent(alert_box);
	assert(alert_box && alert_box != alert_root);
	lv_obj_get_coords(alert_box, &box_area);
	image = image_named(form_root);
	assert(image);
	frame = lv_obj_get_parent(image);
	assert(frame);
	lv_obj_get_coords(frame, &frame_area);
	/* The alert really crosses the row, but never covers all of it. */
	assert(frame_area.x1 <= box_area.x2 && frame_area.x2 >= box_area.x1);
	assert(frame_area.y1 <= box_area.y2 && frame_area.y2 >= box_area.y1);
	assert(!(box_area.x1 <= frame_area.x1 && box_area.x2 >= frame_area.x2 &&
		 box_area.y1 <= frame_area.y1 && box_area.y2 >= frame_area.y2));
	assert(custom.visible);
	assert(custom.hides == hides);
	assert(fplinux_ui_pop(ui));
	lv_obj_update_layout(fplinux_ui_screen(ui));
	assert(custom.visible);
}

/*
 * A callback that hides and re-shows the row keeps the native cancelled
 * bit; only the acknowledgement requeues the request.
 */
static void check_cancelled_after_callout(struct fplinux_ui *ui)
{
	struct fplinux_ui_screen *form = fplinux_ui_form_new(ui, "Cancel");
	struct custom_state custom = { .tag = 505, .colour = 0x001f };
	lv_obj_t *root;
	unsigned int paints;
	int state = -1;

	assert(form && fplinux_ui_form_set_flow(form, true));
	custom.form = form;
	custom.item = fplinux_ui_form_append_custom(form, "Cancel", custom.tag,
						    FPLINUX_UI_ITEM_ALIGN_LEFT,
						    40, 20, custom_paint,
						    custom_visibility, &custom);
	assert(custom.item != SIZE_MAX);
	assert(fplinux_ui_replace(ui, form));
	root = fplinux_ui_screen(ui);
	lv_obj_update_layout(root);
	assert(custom.visible && custom.pending);
	settle_custom_image(&custom);

	/* The callback only queues; the hide and restore follow its return. */
	paints = custom.paints;
	assert(fplinux_ui_form_invalidate_custom(form, custom.item,
						 custom.tag));
	assert(custom.pending && custom.paints > paints);
	assert(fplinux_ui_form_set_hidden(form, custom.item, true));
	assert(fplinux_ui_form_set_hidden(form, custom.item, false));
	assert(custom.visible);
	assert(fplinux_ui_form_custom_paint_state(form, custom.item, custom.tag,
						  &state));
	assert(state == 2);
	paints = custom.paints;
	assert(fplinux_ui_form_custom_paint_done(form, custom.item, custom.tag,
						 false));
	assert(custom.pending && custom.paints > paints);
	settle_custom_image(&custom);
}

/* A tiny valid image for a publish at a chosen live row index. */
static void publish_custom_image(struct fplinux_ui_screen *form, size_t index,
				 int tag)
{
	uint16_t pixels[4] = { 0xf800, 0, 0, 0 };
	lv_image_dsc_t image = {
		.header = {
			.magic = LV_IMAGE_HEADER_MAGIC,
			.cf = LV_COLOR_FORMAT_RGB565,
			.w = 2,
			.h = 2,
			.stride = 2 * sizeof(uint16_t),
		},
		.data_size = sizeof(pixels),
		.data = (const uint8_t *)pixels,
	};

	assert(fplinux_ui_form_set_custom_image(form, index, tag, &image));
}

/*
 * A paint callback may insert an empty row before its own row. The row
 * generation, visibility and grant stay the same while the live index moves;
 * the publish must follow the tag to the new index, not the queued hint.
 */
static void check_index_shift_after_paint(struct fplinux_ui *ui)
{
	struct fplinux_ui_screen *form = fplinux_ui_form_new(ui, "Shift");
	struct custom_state custom = { .tag = 606, .colour = 0xf800 };
	lv_obj_t *root;
	size_t old_index;
	int identity;
	size_t added;
	int state = -1;
	int width;
	int height;
	unsigned int paints;

	assert(form && fplinux_ui_form_set_flow(form, true));
	custom.form = form;
	custom.item = fplinux_ui_form_append_custom(form, "Shift", custom.tag,
						    FPLINUX_UI_ITEM_ALIGN_LEFT,
						    40, 20, custom_paint,
						    custom_visibility, &custom);
	assert(custom.item != SIZE_MAX);
	identity = fplinux_ui_form_item_identity(form, custom.item);
	assert(identity != 0);
	assert(fplinux_ui_replace(ui, form));
	root = fplinux_ui_screen(ui);
	lv_obj_update_layout(root);
	assert(custom.visible && custom.pending);
	settle_custom_image(&custom);

	old_index = custom.item;
	paints = custom.paints;
	assert(fplinux_ui_form_invalidate_custom(form, custom.item,
						 custom.tag));
	assert(custom.pending && custom.paints > paints);

	/*
	 * The app's paint callout inserted an empty StringItem before this row
	 * after the request was queued. The generation is unchanged.
	 */
	added = fplinux_ui_form_append_string(form, NULL, "");
	assert(added > old_index);
	assert(fplinux_ui_form_move_item(form, added, 0));
	custom.item++;
	assert(fplinux_ui_form_item_identity(form, custom.item) == identity);

	assert(fplinux_ui_form_custom_paint_state(form, (size_t)old_index,
						  custom.tag, &state));
	assert(state == 1);
	assert(fplinux_ui_form_get_custom_content_size(
		form, custom.item, custom.tag, &width, &height));
	assert(width > 0 && height > 0);

	/* The stale queued index no longer names this row. */
	{
		uint16_t pixels[4] = { 0xf800, 0, 0, 0 };
		lv_image_dsc_t image = {
			.header = {
				.magic = LV_IMAGE_HEADER_MAGIC,
				.cf = LV_COLOR_FORMAT_RGB565,
				.w = 2,
				.h = 2,
				.stride = 2 * sizeof(uint16_t),
			},
			.data_size = sizeof(pixels),
			.data = (const uint8_t *)pixels,
		};

		assert(!fplinux_ui_form_set_custom_image(
			form, (size_t)old_index, custom.tag, &image));
	}
	publish_custom_image(form, custom.item, custom.tag);
	assert(fplinux_ui_form_custom_paint_done(form, custom.item, custom.tag,
						 true));

	/* The following request must target the live row too. */
	paints = custom.paints;
	assert(fplinux_ui_form_invalidate_custom(form, custom.item,
						 custom.tag));
	assert(custom.pending && custom.paints > paints);
	settle_custom_image(&custom);
}

static void custom_paint(struct fplinux_ui *ui, struct fplinux_ui_screen *form,
			 size_t item, int tag, int width, int height,
			 void *context)
{
	struct custom_state *state = context;

	(void)ui;
	assert(form == state->form && item == state->item && tag == state->tag);
	assert(width > 0 && height > 0);
	state->paint_width = width;
	state->paint_height = height;
	state->pending = true;
	state->paints++;
}

static void custom_visibility(struct fplinux_ui *ui,
			      struct fplinux_ui_screen *form, size_t item,
			      int tag, bool visible, void *context)
{
	struct custom_state *state = context;

	(void)ui;
	assert(form == state->form && item == state->item && tag == state->tag);
	state->visible = visible;
	if (visible)
		state->shows++;
	else
		state->hides++;
}

/* A later VM slice delivers the pixels after the paint request returned. */
static void apply_custom_image(struct custom_state *state)
{
	uint16_t *pixels;
	lv_image_dsc_t image;

	assert(state->pending);
	pixels = malloc((size_t)state->paint_width *
			(size_t)state->paint_height * sizeof(*pixels));
	assert(pixels);
	for (int i = 0; i < state->paint_width * state->paint_height; ++i) {
		int x = i % state->paint_width;
		int y = i / state->paint_width;

		/* The last column and row are the visible-edge sentinel. */
		pixels[i] = x == state->paint_width - 1 ||
					    y == state->paint_height - 1 ?
				    0x001f :
				    (uint16_t)state->colour;
	}
	image = (lv_image_dsc_t){
		.header = {
			.magic = LV_IMAGE_HEADER_MAGIC,
			.cf = LV_COLOR_FORMAT_RGB565,
			.w = (uint32_t)state->paint_width,
			.h = (uint32_t)state->paint_height,
			.stride = (uint32_t)state->paint_width *
				  sizeof(*pixels),
		},
		.data_size = (uint32_t)((size_t)state->paint_width *
					(size_t)state->paint_height *
					sizeof(*pixels)),
		.data = (const uint8_t *)pixels,
	};
	assert(fplinux_ui_form_set_custom_image(state->form, state->item,
						state->tag, &image));
	free(pixels);
	state->pending = false;
	assert(fplinux_ui_form_custom_paint_done(state->form, state->item,
						 state->tag, true));
}

/* A size change can legitimately ask for one more paint after the first. */
static void settle_custom_image(struct custom_state *state)
{
	for (int i = 0; i < 4 && state->pending; ++i)
		apply_custom_image(state);
}

static void application_event(struct fplinux_ui *ui,
			      const struct fplinux_ui_event *event,
			      void *context)
{
	struct flow_application *application = context;

	(void)ui;
	if (event->type == FPLINUX_UI_EVENT_CLOSE)
		application->closed = true;
}

static void check_row(lv_obj_t *root, const char *const *texts, size_t count,
		      int y)
{
	lv_area_t previous = { -1, -1, -1, -1 };

	for (size_t i = 0; i < count; ++i) {
		lv_area_t area = area_of(root, texts[i]);

		assert(area.y1 == y);
		if (i)
			assert(area.x1 > previous.x1);
		previous = area;
	}
}

static void check_flow(struct fplinux_ui *ui)
{
	static const char *const tokens[] = {
		"Gaming: ", "133", " (", "4", ".", "5", " fps)",
	};
	static const char *const unicode[] = { "\xd0\xb8\xcc\x81", " test" };
	struct fplinux_ui_screen *form;
	struct custom_state custom = { .tag = 101, .colour = 0xf800 };
	lv_obj_t *root;
	lv_area_t first;
	lv_area_t next;
	lv_area_t item;
	lv_obj_t *image;
	lv_draw_buf_t *buffer;
	lv_color32_t *pixels;
	int width;
	int height;
	int custom_identity;
	size_t index;

	form = fplinux_ui_form_new(ui, "Flow");
	assert(form && fplinux_ui_form_set_flow(form, true));
	for (size_t i = 0; i < sizeof(tokens) / sizeof(tokens[0]); ++i) {
		index = fplinux_ui_form_append_string(form, NULL, tokens[i]);
		assert(index == i);
		assert(fplinux_ui_form_set_item_layout(
			form, index,
			FPLINUX_UI_ITEM_INLINE | FPLINUX_UI_ITEM_ALIGN_LEFT |
				(i + 1 == sizeof(tokens) / sizeof(tokens[0]) ?
					 FPLINUX_UI_ITEM_NEWLINE_AFTER :
					 0)));
	}
	assert(fplinux_ui_form_append_string(form, NULL, "Next row") ==
	       sizeof(tokens) / sizeof(tokens[0]));

	custom.form = form;
	custom.item = fplinux_ui_form_append_custom(form, "Custom", custom.tag,
						    FPLINUX_UI_ITEM_ALIGN_LEFT,
						    48, 12, custom_paint,
						    custom_visibility, &custom);
	assert(custom.item != SIZE_MAX);
	custom_identity = fplinux_ui_form_item_identity(form, custom.item);
	assert(custom_identity != 0);

	/* A combining sequence and a following token share the label path. */
	index = fplinux_ui_form_append_string(form, NULL, unicode[0]);
	assert(index != SIZE_MAX);
	assert(fplinux_ui_form_set_item_layout(
		form, index,
		FPLINUX_UI_ITEM_INLINE | FPLINUX_UI_ITEM_ALIGN_LEFT));
	assert(fplinux_ui_form_append_string(form, NULL, unicode[1]) ==
	       index + 1);
	assert(fplinux_ui_form_set_item_layout(
		form, index + 1,
		FPLINUX_UI_ITEM_INLINE | FPLINUX_UI_ITEM_ALIGN_LEFT |
			FPLINUX_UI_ITEM_NEWLINE_AFTER));

	/* A wrapped text with a locked width is a rectangle of that width. */
	index = fplinux_ui_form_append_string(
		form, NULL, "one two three four five six seven eight");
	assert(index != SIZE_MAX);
	assert(fplinux_ui_form_set_item_size(form, index, 64, -1));

	assert(fplinux_ui_replace(ui, form));
	root = fplinux_ui_screen(ui);
	lv_obj_update_layout(root);

	first = area_of(root, tokens[0]);
	next = area_of(root, "Next row");
	check_row(root, tokens, sizeof(tokens) / sizeof(tokens[0]), first.y1);
	assert(next.y1 > first.y2);
	assert(area_of(root, unicode[0]).y1 == area_of(root, unicode[1]).y1);

	item = area_of(root, "one two three four five six seven eight");
	assert(lv_area_get_width(&item) <= 64);
	assert(lv_area_get_height(&item) >
	       lv_font_get_line_height(lv_obj_get_style_text_font(
		       label_named(root, tokens[0]), 0)));

	/* The custom row requests pixels, which arrive in a later slice. */
	assert(custom.paints > 0 && custom.pending);
	assert(custom.shows > 0 && custom.visible);
	settle_custom_image(&custom);
	image = image_named(root);
	assert(image);
	buffer = (lv_draw_buf_t *)lv_image_get_src(image);
	assert(buffer && buffer->header.cf == LV_COLOR_FORMAT_ARGB8888);
	assert(buffer->header.w > 0 && buffer->header.h > 0);
	pixels = (lv_color32_t *)buffer->data;
	assert(pixels[0].red >= 0xf8 && pixels[0].green <= 0x08 &&
	       pixels[0].blue <= 0x08 && pixels[0].alpha == 0xff);
	assert(pixels[buffer->header.w * buffer->header.h - 1].blue >= 0xf0);

	/* The frame and image fit the box content; the composed edge is real. */
	{
		int margin;
		int border;
		int gap;
		int label_width;
		int label_height;
		lv_obj_t *box;
		lv_area_t box_area;
		lv_area_t content;
		lv_area_t image_area;

		custom_insets(form, &margin, &border, &gap);
		assert(fplinux_ui_form_get_custom_label_size(
			form, custom.item, custom.tag, -1, &label_width,
			&label_height));
		assert(custom.paint_width ==
		       (label_width > 48 ? label_width : 48));
		assert(custom.paint_height == 12);
		box = lv_obj_get_parent(label_named(root, "Custom"));
		assert(box);
		lv_obj_get_coords(box, &box_area);
		content = (lv_area_t){
			.x1 = box_area.x1 + lv_obj_get_style_pad_left(box, 0),
			.y1 = box_area.y1 + lv_obj_get_style_pad_top(box, 0),
			.x2 = box_area.x2 - lv_obj_get_style_pad_right(box, 0),
			.y2 = box_area.y2 - lv_obj_get_style_pad_bottom(box, 0),
		};
		lv_obj_get_coords(image, &image_area);
		assert(image_area.x1 >= content.x1 &&
		       image_area.x2 <= content.x2);
		assert(image_area.y1 >= content.y1 &&
		       image_area.y2 <= content.y2);
		assert_composed_edge(root, image);
		(void)gap;
		(void)border;
	}

	custom.colour = 0x07e0;
	assert(fplinux_ui_form_invalidate_custom(form, custom.item,
						 custom.tag));
	assert(custom.pending);
	settle_custom_image(&custom);
	image = image_named(root);
	assert(image);
	buffer = (lv_draw_buf_t *)lv_image_get_src(image);
	assert(buffer && buffer->header.cf == LV_COLOR_FORMAT_ARGB8888);
	pixels = (lv_color32_t *)buffer->data;
	assert(pixels[0].green >= 0xf8 && pixels[0].red <= 0x08 &&
	       pixels[0].blue <= 0x08);

	/* A queued paint follows its row when an item is inserted before it. */
	{
		int added;

		custom.colour = 0x001f;
		assert(fplinux_ui_form_invalidate_custom(form, custom.item,
							 custom.tag));
		assert(custom.pending);
		added = fplinux_ui_form_append_string(form, NULL, "inserted");
		assert(added >= 0);
		assert(fplinux_ui_form_move_item(form, (size_t)added, 0));
		custom.item++;
		assert(fplinux_ui_form_item_identity(form, custom.item) ==
		       custom_identity);
		settle_custom_image(&custom);
		assert(fplinux_ui_form_get_custom_content_size(
			form, custom.item, custom.tag, &width, &height));
	}

	/* Changing layout or text re-runs the row policy for neighbours. */
	{
		int left =
			fplinux_ui_form_append_string(form, NULL, "mut-left");
		int right =
			fplinux_ui_form_append_string(form, NULL, "mut-right");
		int empty = fplinux_ui_form_append_string(form, NULL, "");
		int tail =
			fplinux_ui_form_append_string(form, NULL, "mut-tail");
		int multi = fplinux_ui_form_append_string(form, NULL,
							  "multi\nline");
		int after = fplinux_ui_form_append_string(form, NULL,
							  "after-multi");

		assert(left >= 0 && right == left + 1 && empty == right + 1 &&
		       tail == empty + 1 && multi == tail + 1 &&
		       after == multi + 1);
		assert(fplinux_ui_form_set_item_layout(
			form, left,
			FPLINUX_UI_ITEM_INLINE | FPLINUX_UI_ITEM_ALIGN_LEFT));
		assert(fplinux_ui_form_set_item_layout(
			form, right,
			FPLINUX_UI_ITEM_INLINE | FPLINUX_UI_ITEM_ALIGN_LEFT));
		assert(fplinux_ui_form_set_item_layout(
			form, empty,
			FPLINUX_UI_ITEM_INLINE | FPLINUX_UI_ITEM_ALIGN_LEFT));
		assert(fplinux_ui_form_set_item_layout(
			form, tail,
			FPLINUX_UI_ITEM_INLINE | FPLINUX_UI_ITEM_ALIGN_LEFT));
		assert(fplinux_ui_form_set_item_layout(
			form, multi,
			FPLINUX_UI_ITEM_INLINE | FPLINUX_UI_ITEM_ALIGN_LEFT));
		lv_obj_update_layout(root);
		assert(area_of(root, "mut-left").y1 ==
		       area_of(root, "mut-right").y1);
		assert(fplinux_ui_form_set_item_layout(
			form, left,
			FPLINUX_UI_ITEM_INLINE | FPLINUX_UI_ITEM_ALIGN_LEFT |
				FPLINUX_UI_ITEM_NEWLINE_AFTER));
		lv_obj_update_layout(root);
		assert(area_of(root, "mut-right").y1 >
		       area_of(root, "mut-left").y2);

		assert(fplinux_ui_form_set_string(form, empty, "mut-now"));
		assert(fplinux_ui_form_set_item_layout(
			form, empty,
			FPLINUX_UI_ITEM_INLINE | FPLINUX_UI_ITEM_ALIGN_LEFT));
		lv_obj_update_layout(root);
		assert(area_of(root, "mut-now").y1 ==
		       area_of(root, "mut-tail").y1);
		assert(area_of(root, "after-multi").y1 >
		       area_of(root, "multi\nline").y2);
	}

	/* A labelled StringItem measures the text above its label. */
	{
		int labelled = fplinux_ui_form_append_string(form, "Label",
							     "text fits");
		int margin;
		int border;
		int gap;
		int natural_width;
		int natural_height;
		int width_at_120;
		int height_at_120;
		int line;

		assert(labelled >= 0);
		assert(fplinux_ui_form_set_item_size(form, (size_t)labelled,
						     120, -1));
		lv_obj_update_layout(root);
		custom_insets(form, &margin, &border, &gap);
		line = line_height_of(root, "text fits");
		assert(fplinux_ui_form_get_item_preferred_size(
			form, (size_t)labelled, -1, &natural_width,
			&natural_height));
		{
			lv_obj_t *label = label_named(root, "Label");
			lv_obj_t *value = label_named(root, "text fits");
			lv_point_t label_size;
			lv_point_t value_size;
			int expected;

			assert(label && value);
			lv_text_get_size(
				&label_size, lv_label_get_text(label),
				lv_obj_get_style_text_font(label, 0),
				lv_obj_get_style_text_letter_space(label, 0),
				lv_obj_get_style_text_line_space(label, 0),
				LV_COORD_MAX, 0);
			lv_text_get_size(
				&value_size, lv_label_get_text(value),
				lv_obj_get_style_text_font(value, 0),
				lv_obj_get_style_text_letter_space(value, 0),
				lv_obj_get_style_text_line_space(value, 0),
				LV_COORD_MAX, 0);
			expected = (label_size.x > value_size.x ?
					    label_size.x :
					    value_size.x) +
				   2 * margin;
			assert(natural_width == expected);
		}
		assert(fplinux_ui_form_get_item_preferred_size(
			form, (size_t)labelled, 120, &width_at_120,
			&height_at_120));
		assert(width_at_120 <= 120);
		assert(height_at_120 == 2 * line + gap);
		(void)natural_height;
		(void)border;
	}

	/* Newline boundaries break a row once and keep every real empty line. */ {
		int first = fplinux_ui_form_append_string(form, NULL, "A\n");
		int second = fplinux_ui_form_append_string(form, NULL, "\nB");
		int multi = fplinux_ui_form_append_string(form, NULL, "M\n\n");
		int after = fplinux_ui_form_append_string(form, NULL, "N");
		int flag = fplinux_ui_form_append_string(form, NULL, "F\n");
		int following = fplinux_ui_form_append_string(form, NULL, "G");
		int plain = fplinux_ui_form_append_string(form, NULL, "P");
		int leading = fplinux_ui_form_append_string(form, NULL, "\nQ");
		int line;

		assert(first >= 0 && second == first + 1 &&
		       multi == second + 1 && after == multi + 1 &&
		       flag == after + 1 && following == flag + 1 &&
		       plain == following + 1 && leading == plain + 1);
		assert(fplinux_ui_form_set_item_layout(
			form, (size_t)flag,
			FPLINUX_UI_ITEM_INLINE |
				FPLINUX_UI_ITEM_NEWLINE_AFTER));
		assert(fplinux_ui_form_set_item_layout(form, (size_t)following,
						       FPLINUX_UI_ITEM_INLINE));
		lv_obj_update_layout(root);
		assert(!strcmp(fplinux_ui_form_get_text(form, (size_t)first),
			       "A\n"));
		assert(!strcmp(fplinux_ui_form_get_text(form, (size_t)second),
			       "\nB"));
		/* The trailing newline of A is the row break to B, not a line. */
		assert(label_named(root, "A\n") == NULL);
		line = line_height_of(root, "A");
		assert(lv_obj_get_height(text_label(root, "A")) == line);
		assert(area_of(root, "A").y2 < area_of(root, "\nB").y1);
		assert(lv_obj_get_height(text_label(root, "\nB")) == 2 * line);
		assert(lv_obj_get_height(text_label(root, "M\n")) == 2 * line);
		assert(lv_obj_get_height(text_label(root, "F")) == line);
		assert(area_of(root, "F").y2 < area_of(root, "G").y1);
		/* A leading newline is the one break to the previous item. */
		assert(!strcmp(fplinux_ui_form_get_text(form, (size_t)leading),
			       "\nQ"));
		assert(label_named(root, "\nQ") == NULL);
		assert(lv_obj_get_height(text_label(root, "Q")) == line);
		assert(area_of(root, "P").y2 < area_of(root, "Q").y1);
	}

	/* A zero alignment bit inherits the previous explicit alignment. */
	{
		int right = fplinux_ui_form_append_string(form, NULL, "right");
		int inherited =
			fplinux_ui_form_append_string(form, NULL, "inherit");
		int left = fplinux_ui_form_append_string(form, NULL, "left");

		assert(right >= 0 && inherited == right + 1 &&
		       left == inherited + 1);
		assert(fplinux_ui_form_set_item_layout(
			form, (size_t)right,
			FPLINUX_UI_ITEM_INLINE | FPLINUX_UI_ITEM_ALIGN_RIGHT));
		assert(fplinux_ui_form_set_item_layout(form, (size_t)inherited,
						       FPLINUX_UI_ITEM_INLINE));
		assert(fplinux_ui_form_set_item_layout(
			form, (size_t)left,
			FPLINUX_UI_ITEM_INLINE | FPLINUX_UI_ITEM_ALIGN_LEFT));
		lv_obj_update_layout(root);
		assert(lv_obj_get_style_text_align(text_label(root, "right"),
						   0) == LV_TEXT_ALIGN_RIGHT);
		assert(lv_obj_get_style_text_align(text_label(root, "inherit"),
						   0) == LV_TEXT_ALIGN_RIGHT);
		assert(lv_obj_get_style_text_align(text_label(root, "left"),
						   0) == LV_TEXT_ALIGN_LEFT);
	}

	/* Mixed controls keep their own data path while flow owns placement. */
	{
		static const char *const choices[] = { "One", "Two" };
		int field = fplinux_ui_form_append_text_field(
			form, "Field", "text", 32, FPLINUX_UI_TEXT_ANY);
		int choice = fplinux_ui_form_append_choice(
			form, "Choice", FPLINUX_UI_CHOICE_EXCLUSIVE, choices,
			2);

		assert(field >= 0 && choice == field + 1);
		assert(fplinux_ui_form_set_text(form, (size_t)field, "edited"));
		assert(!strcmp(fplinux_ui_form_get_text(form, (size_t)field),
			       "edited"));
		assert(fplinux_ui_form_get_choice(form, (size_t)choice) == 0);
		fplinux_ui_form_set_choice(form, (size_t)choice, 1);
		assert(fplinux_ui_form_get_choice(form, (size_t)choice) == 1);
		lv_obj_update_layout(root);
		{
			lv_obj_t *label = label_named(root, "Choice");
			lv_obj_t *box = label ? lv_obj_get_parent(label) : NULL;
			int margin;
			int border;
			int gap;

			assert(label && box);
			custom_insets(form, &margin, &border, &gap);
			assert(lv_obj_get_style_pad_left(label, 0) == margin);
			assert(lv_obj_get_style_pad_right(label, 0) == margin);
			assert(lv_obj_get_style_pad_left(box, 0) == 0);
			assert(lv_obj_get_style_pad_right(box, 0) == 0);
			(void)border;
			(void)gap;
		}
	}

	/* Hiding and showing changes real item visibility and repaints. */
	{
		unsigned int before = custom.paints;
		unsigned int hides = custom.hides;

		assert(fplinux_ui_form_set_hidden(form, custom.item, true));
		assert(!custom.visible && custom.hides > hides);
		assert(fplinux_ui_form_set_hidden(form, custom.item, false));
		assert(custom.visible);
		assert(custom.paints > before && custom.pending);
		settle_custom_image(&custom);
	}

	/* A custom row takes focus and item commands. */
	{
		const struct fplinux_ui_command command = {
			.id = 77,
			.type = FPLINUX_UI_COMMAND_ITEM,
			.label = "Use",
		};

		assert(fplinux_ui_form_add_item_command(form, custom.item,
							&command));
		fplinux_ui_form_set_focus(form, custom.item);
		assert(fplinux_ui_form_get_focus(form) == custom.item);
	}

	/* The requested content size is granted and reported. */
	fplinux_ui_form_set_focus(form, custom.item);
	lv_obj_update_layout(root);
	assert(fplinux_ui_form_set_custom_size(form, custom.item, custom.tag,
					       80, 16));
	assert(custom.pending);
	settle_custom_image(&custom);
	assert(fplinux_ui_form_get_custom_content_size(
		form, custom.item, custom.tag, &width, &height));
	{
		int margin;
		int border;
		int gap;
		int label_width;
		int label_height;

		custom_insets(form, &margin, &border, &gap);
		assert(fplinux_ui_form_get_custom_label_size(
			form, custom.item, custom.tag, -1, &label_width,
			&label_height));
		assert(width == (label_width > 80 ? label_width : 80));
		assert(height == 16);
		(void)label_height;
		(void)border;
		(void)gap;
	}

	/* A locked total Item size leaves the label outside the content. */
	fplinux_ui_form_set_focus(form, custom.item);
	lv_obj_update_layout(root);
	assert(fplinux_ui_form_set_custom_locked_size(form, custom.item,
						      custom.tag, 120, 80));
	assert(custom.visible);
	assert(custom.pending);
	settle_custom_image(&custom);
	assert(fplinux_ui_form_get_custom_content_size(
		form, custom.item, custom.tag, &width, &height));
	{
		int margin;
		int border;
		int gap;
		int label_width;
		int label_height;

		custom_insets(form, &margin, &border, &gap);
		assert(fplinux_ui_form_get_custom_label_size(
			form, custom.item, custom.tag, 120 - 2 * margin,
			&label_width, &label_height));
		assert(width == 120 - 2 * margin - 2 * border);
		assert(height == 80 - label_height - gap - 2 * border);
		(void)label_width;
		assert_composed_edge(root, image_named(root));
	}

	/* The native label size belongs to this row generation only. */
	{
		int label_width;
		int label_height;

		assert(fplinux_ui_form_get_custom_label_size(
			form, custom.item, custom.tag, -1, &label_width,
			&label_height));
		assert(label_width > 0 && label_height > 0);
		assert(!fplinux_ui_form_get_custom_label_size(
			form, custom.item, custom.tag + 1, -1, &label_width,
			&label_height));
	}

	/* Scrolling the row fully away and back is a real hide/show cycle. */
	{
		unsigned int hides = custom.hides;
		int field = -1;

		for (int i = 0; i < 12; ++i) {
			char text[32];

			assert(snprintf(text, sizeof(text), "scroll row %d",
					i) < (int)sizeof(text));
			assert(fplinux_ui_form_append_string(form, NULL,
							     text) != SIZE_MAX);
		}
		field = fplinux_ui_form_append_text_field(
			form, "Last", "value", 16, FPLINUX_UI_TEXT_ANY);
		assert(field >= 0);
		fplinux_ui_form_set_focus(form, (size_t)field);
		lv_obj_update_layout(root);
		assert(!custom.visible && custom.hides > hides);
		fplinux_ui_form_set_focus(form, custom.item);
		lv_obj_update_layout(root);
		assert(custom.visible);
		/* A visible row paints on request after the hide/show cycle. */
		assert(fplinux_ui_form_invalidate_custom(form, custom.item,
							 custom.tag));
		assert(custom.pending);
		settle_custom_image(&custom);
	}

	/* A valid image with a stale tag must still be rejected. */
	{
		uint16_t pixel = 0;
		lv_image_dsc_t stale = {
			.header = {
				.magic = LV_IMAGE_HEADER_MAGIC,
				.cf = LV_COLOR_FORMAT_RGB565,
				.w = 1,
				.h = 1,
				.stride = sizeof(pixel),
			},
			.data_size = sizeof(pixel),
			.data = (const uint8_t *)&pixel,
		};

		assert(!fplinux_ui_form_set_custom_image(
			form, custom.item, custom.tag + 1, &stale));
	}

	/* One pending paint: hide cancels, an ack requeues, errors do not retry. */
	{
		struct fplinux_ui_screen *cancelForm =
			fplinux_ui_form_new(ui, "Cancel");
		struct custom_state cancel = {
			.tag = 202,
			.colour = 0x07e0,
		};
		unsigned int before;
		int state = -1;

		assert(cancelForm);
		assert(fplinux_ui_form_set_flow(cancelForm, true));
		cancel.form = cancelForm;
		cancel.item = fplinux_ui_form_append_custom(
			cancelForm, "Cancel", cancel.tag,
			FPLINUX_UI_ITEM_ALIGN_LEFT, 40, 12, custom_paint,
			custom_visibility, &cancel);
		assert(cancel.item != SIZE_MAX);
		assert(fplinux_ui_replace(ui, cancelForm));
		root = fplinux_ui_screen(ui);
		lv_obj_update_layout(root);
		assert(cancel.visible && cancel.pending);
		settle_custom_image(&cancel);

		before = cancel.paints;
		assert(fplinux_ui_form_invalidate_custom(
			cancelForm, cancel.item, cancel.tag));
		assert(cancel.pending);
		assert(fplinux_ui_form_set_hidden(cancelForm, cancel.item,
						  true));
		assert(!cancel.visible);
		assert(fplinux_ui_form_custom_paint_state(
			cancelForm, cancel.item, cancel.tag, &state));
		assert(state == 2);
		assert(fplinux_ui_form_custom_paint_done(
			cancelForm, cancel.item, cancel.tag, false));
		assert(fplinux_ui_form_custom_paint_state(
			cancelForm, cancel.item, cancel.tag, &state));
		assert(state == 0);
		assert(fplinux_ui_form_set_hidden(cancelForm, cancel.item,
						  false));
		assert(cancel.visible);
		assert(cancel.pending && cancel.paints > before);
		settle_custom_image(&cancel);

		assert(fplinux_ui_form_invalidate_custom(
			cancelForm, cancel.item, cancel.tag));
		assert(cancel.pending);
		before = cancel.paints;
		assert(fplinux_ui_form_custom_paint_failed(
			cancelForm, cancel.item, cancel.tag));
		assert(fplinux_ui_form_custom_paint_state(
			cancelForm, cancel.item, cancel.tag, &state));
		assert(state == 0);
		assert(cancel.paints == before);
		assert(fplinux_ui_form_invalidate_custom(
			cancelForm, cancel.item, cancel.tag));
		assert(cancel.pending);
		settle_custom_image(&cancel);

		/* The default native Form (flow off) keeps the full raw text. */
		assert(fplinux_ui_form_set_flow(cancelForm, false));
		{
			int raw = fplinux_ui_form_append_string(cancelForm,
								NULL, "A\n");
			int after = fplinux_ui_form_append_string(cancelForm,
								  NULL, "B");
			lv_obj_t *label;
			int line;

			assert(raw >= 0 && after == raw + 1);
			lv_obj_update_layout(root);
			assert(!strcmp(fplinux_ui_form_get_text(cancelForm,
								(size_t)raw),
				       "A\n"));
			label = label_named(root, "A\n");
			assert(label);
			line = lv_font_get_line_height(
				lv_obj_get_style_text_font(label, 0));
			assert(lv_obj_get_height(label) >= 2 * line);
		}
	}

	check_newlines(ui);
	check_flow_off(ui);
	check_custom_label_wrap(ui);
	check_alert_visibility(ui);
	check_cancelled_after_callout(ui);
	check_index_shift_after_paint(ui);
	check_page_rows_overflow(ui);

	fplinux_ui_quit(ui);
}

static void flow_timer(lv_timer_t *timer)
{
	struct fplinux_ui *ui = lv_timer_get_user_data(timer);

	lv_timer_delete(timer);
	check_flow(ui);
}

int fplinux_ui_test_form_flow_client(int control)
{
	struct flow_application application = { 0 };
	struct fplinux_ui *ui = fplinux_ui_open(
		"org.fplinux.form-flow-test", application_event, &application);

	(void)control;
	assert(ui);
	application.ui = ui;
	lv_timer_create(flow_timer, 100, ui);
	assert(fplinux_ui_run(ui) == 0);
	fplinux_ui_close(ui);
	puts("form-flow: ok");
	return 0;
}
