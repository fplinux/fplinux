/* SPDX-License-Identifier: GPL-2.0-only */
/* The VM queue and runtime surface are controlled; LVGL and frame are real. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <kni.h>
#include <lcdlf_export.h>
#include <gxj_screen_buffer.h>
#include <midpEvents.h>
#include <fplinux/fplinux-ui-frame.h>
#include <fplinux/fplinux-ui-frame-private.h>
#include <fplinux/fplinux-ui-screen.h>

#include "fplinux-pm-app.h"
#include "fplinux-pm-canvas-core.h"
#include "fplinux-pm-canvas.h"
#include "fplinux-pm-vm.h"

extern gxj_screen_buffer gxj_system_screen_buffer;
extern jint javax_microedition_lcdui_CanvasLFImpl_createCanvas0(void);
extern void javax_microedition_lcdui_CanvasLFImpl_prepare0(void);
extern void javax_microedition_lcdui_CanvasLFImpl_activate0(void);
extern void javax_microedition_lcdui_CanvasLFImpl_deactivate0(void);
extern void javax_microedition_lcdui_CanvasLFImpl_painting0(void);

struct fplinux_ui {
	lv_display_t *display;
	lv_obj_t *root;
	struct fplinux_ui_metrics metrics;
	struct fplinux_ui_theme theme;
	int width, height;
	bool fullscreen;
};

struct fplinux_ui_screen {
	lv_obj_t *object;
};

static struct fplinux_ui ui;
static struct fplinux_ui_screen screen;
static fplinux_pm_app_resize_fn resize_handler;
static void *resize_context;
static unsigned int preset;
static bool custom;
static bool surface_visible = true;
static MidpEvent last_event;
static unsigned int event_count;
static uint16_t draw[16];
jint fplinux_pm_test_parameters[5];

struct fplinux_ui *fplinux_pm_app_ui(void)
{
	return &ui;
}
bool fplinux_pm_app_fixed_canvas_size(int *width, int *height)
{
	if (!custom)
		return fplinux_pm_canvas_preset(preset, width, height);
	*width = 640;
	*height = 360;
	return true;
}
struct fplinux_ui_view_settings fplinux_pm_app_view_settings(void)
{
	return (struct fplinux_ui_view_settings){ FPLINUX_RGB565_FIT,
						  FPLINUX_RGB565_ROTATE_0 };
}
void fplinux_pm_app_loaded(void)
{
}
bool fplinux_pm_app_set_fullscreen(bool fullscreen)
{
	(void)fullscreen;
	return true;
}
void fplinux_pm_app_set_resize_handler(fplinux_pm_app_resize_fn handler,
				       void *context)
{
	resize_handler = handler;
	resize_context = context;
}
enum fplinux_pm_vm_state fplinux_pm_vm_get_state(void)
{
	return FPLINUX_PM_VM_RUNNING;
}
void StoreMIDPEventInVmThread(MidpEvent event, int isolate)
{
	assert(isolate == 0);
	last_event = event;
	++event_count;
}
lv_obj_t *fplinux_ui_screen(struct fplinux_ui *value)
{
	return value->root;
}
int fplinux_ui_width(const struct fplinux_ui *value)
{
	return value->width;
}
int fplinux_ui_height(const struct fplinux_ui *value)
{
	return value->height;
}
bool fplinux_ui_is_visible(const struct fplinux_ui *value)
{
	(void)value;
	return surface_visible;
}
bool fplinux_ui_is_fullscreen(const struct fplinux_ui *value)
{
	return value->fullscreen;
}
const struct fplinux_ui_metrics *
fplinux_ui_metrics(const struct fplinux_ui *value)
{
	return &value->metrics;
}
const struct fplinux_ui_theme *fplinux_ui_theme(const struct fplinux_ui *value)
{
	return &value->theme;
}
struct fplinux_ui_screen *fplinux_ui_canvas_new(struct fplinux_ui *value,
						const char *title)
{
	(void)title;
	screen.object = lv_obj_create(value->root);
	lv_obj_remove_style_all(screen.object);
	lv_obj_set_size(screen.object, 4, 4);
	return &screen;
}
lv_obj_t *fplinux_ui_canvas_object(struct fplinux_ui_screen *canvas)
{
	return canvas->object;
}
void fplinux_ui_canvas_set_key_handler(struct fplinux_ui_screen *canvas,
				       fplinux_ui_canvas_key_cb handler,
				       void *context)
{
	(void)canvas;
	(void)handler;
	(void)context;
}
void fplinux_pm_canvas_key(struct fplinux_ui *value,
			   struct fplinux_ui_screen *canvas,
			   const struct fplinux_ui_key *key, void *context)
{
	(void)value;
	(void)canvas;
	(void)key;
	(void)context;
}
void fplinux_pm_keys_reset(void)
{
}
void fplinux_pm_keys_cleanup(void)
{
}
void fplinux_pm_device_canvas_shown(bool shown)
{
	(void)shown;
}
void fplinux_pm_device_cleanup(void)
{
}

static void flush_display(lv_display_t *display, const lv_area_t *area,
			  uint8_t *pixels)
{
	(void)area;
	(void)pixels;
	lv_display_flush_ready(display);
}

static void set_parameter(jint value, void (*native)(void))
{
	fplinux_pm_test_parameters[0] = value;
	native();
}

static void tick(void)
{
	lv_tick_inc(20);
	lv_timer_handler();
}

static void set_surface_visible(bool visible)
{
	surface_visible = visible;
	fplinux_ui_frames_set_visible(&ui, visible);
}

static void expect_published(int width, int height, const uint16_t *expected)
{
	lv_obj_t *container = lv_obj_get_child(screen.object, 0);
	lv_obj_t *canvas = lv_obj_get_child(container, 0);
	const lv_image_dsc_t *image = lv_canvas_get_image(canvas);

	assert(image->header.w == (uint32_t)width);
	assert(image->header.h == (uint32_t)height);
	assert(image->header.stride == (uint32_t)width * 2);
	assert(!memcmp(lv_canvas_get_buf(canvas), expected,
		       (size_t)width * (size_t)height * sizeof(uint16_t)));
}

static void test_native_resize(jint peer)
{
	assert(lcdlf_get_screen_width(0) == 4);
	assert(lcdlf_get_screen_height(0) == 4);
	lcdlf_set_fullscreen_mode(0, KNI_TRUE);
	assert(lcdlf_get_screen_width(0) == 4);
	assert(lcdlf_get_screen_height(0) == 6);
	lcdlf_set_fullscreen_mode(0, KNI_FALSE);
	assert(lcdlf_get_screen_height(0) == 4);
	set_parameter(peer, javax_microedition_lcdui_CanvasLFImpl_deactivate0);
	/* The runtime changed its surface while the Canvas was behind Home. */
	ui.width = 3;
	set_parameter(peer, javax_microedition_lcdui_CanvasLFImpl_activate0);
	assert(resize_handler);
	resize_handler(resize_context);
	assert(lcdlf_get_screen_width(0) == 3);
	assert(lcdlf_get_screen_height(0) == 4);
	assert(event_count == 1 && last_event.type == ROTATION_EVENT);
	assert(last_event.DISPLAY == 1);
}

static void test_preset_paint(jint peer)
{
	const uint16_t first[] = {
		0xf800, 0xf800, 0x07e0, 0x07e0, 0xf800, 0xf800, 0x07e0, 0x07e0,
		0x001f, 0x001f, 0xffff, 0xffff, 0x001f, 0x001f, 0xffff, 0xffff,
	};
	const uint16_t second[16] = { 0 };
	uint16_t *pixels = gxj_system_screen_buffer.pixelData;

	assert(lcdlf_get_screen_width(0) == 128);
	assert(lcdlf_get_screen_height(0) == 128);
	lcdlf_set_fullscreen_mode(0, KNI_TRUE);
	assert(lcdlf_get_screen_width(0) == 128);
	assert(lcdlf_get_screen_height(0) == 128);
	lcdlf_set_fullscreen_mode(0, KNI_FALSE);
	for (int y = 0; y < 128; ++y)
		for (int x = 0; x < 128; ++x)
			pixels[y * 128 + x] =
				y < 64 ? (x < 64 ? 0xf800 : 0x07e0) :
					 (x < 64 ? 0x001f : 0xffff);
	lcdlf_refresh(0, 0, 0, 128, 128);
	expect_published(4, 4, first);
	set_parameter(1, javax_microedition_lcdui_CanvasLFImpl_painting0);
	memset(pixels, 0, 128 * 128 * sizeof(*pixels));
	lcdlf_refresh(0, 0, 0, 128, 128);
	lv_obj_invalidate(ui.root);
	lv_refr_now(ui.display);
	expect_published(4, 4, first);
	set_parameter(0, javax_microedition_lcdui_CanvasLFImpl_painting0);
	lcdlf_refresh(0, 0, 0, 128, 128);
	tick();
	expect_published(4, 4, second);
	set_parameter(peer, javax_microedition_lcdui_CanvasLFImpl_deactivate0);
	ui.width = 3;
	set_parameter(peer, javax_microedition_lcdui_CanvasLFImpl_activate0);
	resize_handler(resize_context);
	assert(lcdlf_get_screen_width(0) == 128);
	assert(lcdlf_get_screen_height(0) == 128);
	assert(event_count == 0);
}

static void test_custom_size(void)
{
	const uint16_t expected[] = {
		0,	0,	0,	0,	0xf800, 0xf800, 0xf800, 0xf800,
		0x07e0, 0x07e0, 0x07e0, 0x07e0, 0,	0,	0,	0,
	};
	uint16_t *pixels = gxj_system_screen_buffer.pixelData;

	assert(lcdlf_get_screen_width(0) == 640);
	assert(lcdlf_get_screen_height(0) == 360);
	lcdlf_set_fullscreen_mode(0, KNI_TRUE);
	assert(lcdlf_get_screen_width(0) == 640);
	assert(lcdlf_get_screen_height(0) == 360);
	lcdlf_set_fullscreen_mode(0, KNI_FALSE);
	assert(pixels == gxj_system_screen_buffer.pixelData);
	for (int y = 0; y < 360; ++y)
		for (int x = 0; x < 640; ++x)
			pixels[y * 640 + x] = y < 180 ? 0xf800 : 0x07e0;
	lcdlf_refresh(0, 0, 0, 640, 360);
	expect_published(4, 4, expected);
}

/*
 * A completed refresh while the surface is hidden must not reach the image
 * LVGL shows: the show/flush handoff publishes it, exactly as a hidden
 * present() retains its damage.
 */
static void test_hidden(void)
{
	const uint16_t placed[] = {
		0xf800, 0x07e0, 0x001f, 0xffff, 0x001f, 0xffff, 0xf800, 0x07e0,
		0x07e0, 0x001f, 0xffff, 0xf800, 0xffff, 0xf800, 0x07e0, 0x001f,
	};
	const uint16_t painted[] = {
		0x1111, 0x2222, 0x3333, 0x4444, 0x5555, 0x6666, 0x7777, 0x8888,
		0x9999, 0xaaaa, 0xbbbb, 0xcccc, 0xdddd, 0xeeee, 0x1234, 0x5678,
	};
	uint16_t *pixels = gxj_system_screen_buffer.pixelData;

	for (int i = 0; i < 16; ++i)
		pixels[i] = placed[i];
	lcdlf_refresh(0, 0, 0, 4, 4);
	expect_published(4, 4, placed);
	/* End the slice so the next refresh renders at once, as after a flush. */
	tick();
	set_surface_visible(false);
	for (int i = 0; i < 16; ++i)
		pixels[i] = painted[i];
	lcdlf_refresh(0, 0, 0, 4, 4);
	expect_published(4, 4, placed);
	tick();
	expect_published(4, 4, placed);
	set_surface_visible(true);
	tick();
	expect_published(4, 4, painted);
}

/* A shrink rewrites the whole new stride before the frame is shown. */
static void test_shrink(void)
{
	const uint16_t wide[] = {
		0x0101, 0x0202, 0x0303, 0x0404, 0x0505, 0x0606, 0x0707, 0x0808,
		0x0909, 0x0a0a, 0x0b0b, 0x0c0c, 0x0d0d, 0x0e0e, 0x0f0f, 0x1010,
	};
	const uint16_t narrow[] = {
		0xf001, 0xf002, 0xf003, 0xf004, 0xf005, 0xf006,
		0xf007, 0xf008, 0xf009, 0xf00a, 0xf00b, 0xf00c,
	};
	uint16_t *pixels = gxj_system_screen_buffer.pixelData;

	for (int i = 0; i < 16; ++i)
		pixels[i] = wide[i];
	lcdlf_refresh(0, 0, 0, 4, 4);
	expect_published(4, 4, wide);
	tick();
	/* The runtime shrinks its surface to three columns. */
	ui.width = 3;
	assert(resize_handler);
	resize_handler(resize_context);
	assert(lcdlf_get_screen_width(0) == 3);
	assert(lcdlf_get_screen_height(0) == 4);
	assert(pixels == gxj_system_screen_buffer.pixelData);
	for (int i = 0; i < 12; ++i)
		pixels[i] = narrow[i];
	lcdlf_refresh(0, 0, 0, 3, 4);
	expect_published(3, 4, narrow);
	tick();
	expect_published(3, 4, narrow);
}

/*
 * A hidden geometry change shows the new empty frame, as a hidden STAGED
 * resize did, not the old image; the completed guest frame appears only
 * after the paint and the flush.
 */
static void test_hidden_shrink(void)
{
	const uint16_t placed[] = {
		0xf800, 0x07e0, 0x001f, 0xffff, 0x001f, 0xffff, 0xf800, 0x07e0,
		0x07e0, 0x001f, 0xffff, 0xf800, 0xffff, 0xf800, 0x07e0, 0x001f,
	};
	const uint16_t painted[] = {
		0x1111, 0x2222, 0x3333, 0x4444, 0x5555, 0x6666,
		0x7777, 0x8888, 0x9999, 0xaaaa, 0xbbbb, 0xcccc,
	};
	const uint16_t empty[12] = { 0 };
	uint16_t *pixels = gxj_system_screen_buffer.pixelData;

	for (int i = 0; i < 16; ++i)
		pixels[i] = placed[i];
	lcdlf_refresh(0, 0, 0, 4, 4);
	expect_published(4, 4, placed);
	tick();
	set_surface_visible(false);
	/* The runtime changes the geometry while the app is hidden. */
	ui.width = 3;
	assert(resize_handler);
	resize_handler(resize_context);
	assert(lcdlf_get_screen_width(0) == 3);
	assert(lcdlf_get_screen_height(0) == 4);
	for (int i = 0; i < 12; ++i)
		pixels[i] = painted[i];
	lcdlf_refresh(0, 0, 0, 3, 4);
	expect_published(3, 4, empty);
	/* First show during a paint: LVGL already sees the new empty frame. */
	set_surface_visible(true);
	set_parameter(1, javax_microedition_lcdui_CanvasLFImpl_painting0);
	tick();
	lv_obj_invalidate(ui.root);
	lv_refr_now(ui.display);
	expect_published(3, 4, empty);
	/* The paint ends and its refresh copies the complete guest frame. */
	set_parameter(0, javax_microedition_lcdui_CanvasLFImpl_painting0);
	lcdlf_refresh(0, 0, 0, 3, 4);
	expect_published(3, 4, painted);
	tick();
	expect_published(3, 4, painted);
}

int main(int argc, char **argv)
{
	jint peer;

	if (argc != 2)
		return 2;
	preset = strcmp(argv[1], "preset") == 0 ? 1 : 0;
	custom = !strcmp(argv[1], "custom");
	lv_init();
	ui.display = lv_display_create(4, 4);
	assert(ui.display);
	ui.root = lv_display_get_screen_active(ui.display);
	ui.width = ui.metrics.screen_width = 4;
	ui.height = 4;
	ui.metrics.screen_height = 6;
	ui.metrics.status_height = 1;
	ui.metrics.softkey_height = 1;
	ui.theme.background = lv_color_black();
	lv_display_set_color_format(ui.display, LV_COLOR_FORMAT_RGB565);
	lv_display_set_buffers(ui.display, draw, NULL, sizeof(draw),
			       LV_DISPLAY_RENDER_MODE_FULL);
	lv_display_set_flush_cb(ui.display, flush_display);
	assert(lcdlf_ui_init() == 0);
	peer = javax_microedition_lcdui_CanvasLFImpl_createCanvas0();
	assert(peer);
	set_parameter(0, javax_microedition_lcdui_CanvasLFImpl_prepare0);
	set_parameter(peer, javax_microedition_lcdui_CanvasLFImpl_activate0);
	if (custom)
		test_custom_size();
	else if (preset)
		test_preset_paint(peer);
	else if (!strcmp(argv[1], "hidden"))
		test_hidden();
	else if (!strcmp(argv[1], "hidden-shrink"))
		test_hidden_shrink();
	else if (!strcmp(argv[1], "shrink"))
		test_shrink();
	else
		test_native_resize(peer);
	lcdlf_ui_finalize();
	lv_display_delete(ui.display);
	lv_deinit();
	printf("%s: ok\n", argv[1]);
	return 0;
}
