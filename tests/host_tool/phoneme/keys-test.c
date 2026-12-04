/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <linux/input-event-codes.h>
#include <midpEvents.h>
#include <stdio.h>
#include <stdlib.h>

#include "fplinux-pm-canvas.h"
#include "fplinux-pm-vm.h"
#include "fplinux-pm-app.h"

struct lv_timer {
	lv_timer_cb_t callback;
	bool paused;
};

static lv_timer_t timer;
static MidpEvent events[8];
static size_t event_count;
static enum fplinux_rgb565_rotation rotation;
static bool numeric;
static bool motorola_soft_keys;
int gForegroundDisplayId = 1;

struct fplinux_ui_view_settings fplinux_pm_app_view_settings(void)
{
	return (struct fplinux_ui_view_settings){ FPLINUX_RGB565_FIT,
						  rotation };
}

bool fplinux_pm_app_numeric_keys(void)
{
	return numeric;
}

bool fplinux_pm_app_motorola_soft_keys(void)
{
	return motorola_soft_keys;
}

struct fplinux_ui *fplinux_pm_canvas_ui(void)
{
	return (struct fplinux_ui *)&timer;
}

bool fplinux_pm_canvas_is_active(const struct fplinux_ui_screen *screen)
{
	return screen != NULL;
}

bool fplinux_ui_is_visible(const struct fplinux_ui *ui)
{
	(void)ui;
	return true;
}

enum fplinux_ui_lifecycle fplinux_ui_lifecycle(const struct fplinux_ui *ui)
{
	(void)ui;
	return FPLINUX_UI_FOREGROUND;
}

enum fplinux_pm_vm_state fplinux_pm_vm_get_state(void)
{
	return FPLINUX_PM_VM_RUNNING;
}

int GetEventQueueFreeCount(int isolate)
{
	assert(!isolate);
	return 32;
}

void StoreMIDPEventInVmThread(MidpEvent event, int isolate)
{
	assert(!isolate && event_count < 8);
	events[event_count++] = event;
}

lv_timer_t *lv_timer_create(lv_timer_cb_t callback, uint32_t period,
			    void *context)
{
	(void)context;
	assert(period == 500);
	timer.callback = callback;
	return &timer;
}

void lv_timer_pause(lv_timer_t *clock)
{
	clock->paused = true;
}
void lv_timer_resume(lv_timer_t *clock)
{
	clock->paused = false;
}
void lv_timer_reset(lv_timer_t *clock)
{
	(void)clock;
}
void lv_timer_set_period(lv_timer_t *clock, uint32_t period)
{
	(void)clock;
	assert(period == 100 || period == 500);
}
void lv_timer_delete(lv_timer_t *clock)
{
	(void)clock;
}

static void test_held_keys(struct fplinux_ui_screen *canvas)
{
	struct fplinux_ui_key phone = {
		.code = KEY_NUMERIC_2,
		.pressed = true,
	};
	static const int actions[] = { 1, 3, 2 };

	fplinux_pm_canvas_key(NULL, canvas, &phone, NULL);
	/* A repeated physical press is not another MIDP_PRESSED. */
	fplinux_pm_canvas_key(NULL, canvas, &phone, NULL);
	assert(!timer.paused);
	assert(event_count == 1);
	timer.callback(&timer);
	fplinux_pm_keys_cancel();
	phone.pressed = false;
	fplinux_pm_canvas_key(NULL, canvas, &phone, NULL);
	assert(timer.paused && event_count == 3);
	for (size_t i = 0; i < 3; ++i) {
		assert(events[i].type == 1 && events[i].action == actions[i]);
		assert(events[i].character == '2' && events[i].display == 1);
	}
	event_count = 0;
	rotation = FPLINUX_RGB565_ROTATE_90;
	phone.code = KEY_UP;
	phone.pressed = true;
	fplinux_pm_canvas_key(NULL, canvas, &phone, NULL);
	rotation = FPLINUX_RGB565_ROTATE_270;
	timer.callback(&timer);
	phone.pressed = false;
	fplinux_pm_canvas_key(NULL, canvas, &phone, NULL);
	assert(event_count == 3);
	assert(events[0].character == -3 && events[0].action == 1);
	assert(events[1].character == -3 && events[1].action == 3);
	assert(events[2].character == -3 && events[2].action == 2);

	event_count = 0;
	numeric = true;
	rotation = FPLINUX_RGB565_ROTATE_90;
	phone.pressed = true;
	struct fplinux_ui_key digit = {
		.code = KEY_NUMERIC_4,
		.pressed = true,
	};

	fplinux_pm_canvas_key(NULL, canvas, &phone, NULL);
	fplinux_pm_canvas_key(NULL, canvas, &digit, NULL);
	assert(event_count == 1 && events[0].action == 1 &&
	       events[0].character == '4');
	phone.pressed = false;
	fplinux_pm_canvas_key(NULL, canvas, &phone, NULL);
	assert(event_count == 1 && !timer.paused);
	timer.callback(&timer);
	assert(event_count == 2 && events[1].action == 3 &&
	       events[1].character == '4');
	fplinux_pm_keys_cancel();
	assert(event_count == 3 && events[2].action == 2 &&
	       events[2].character == '4' && timer.paused);
	digit.pressed = false;
	fplinux_pm_canvas_key(NULL, canvas, &digit, NULL);
	assert(event_count == 3);
	phone.code = KEY_OK;
	phone.pressed = true;
	fplinux_pm_canvas_key(NULL, canvas, &phone, NULL);
	assert(event_count == 4 && events[3].action == 1 &&
	       events[3].character == '5');
	fplinux_pm_keys_reset();
	assert(timer.paused);
	fplinux_pm_canvas_key(NULL, canvas, &phone, NULL);
	phone.pressed = false;
	fplinux_pm_canvas_key(NULL, canvas, &phone, NULL);
	assert(event_count == 6 && events[4].action == 1 &&
	       events[4].character == '5' && events[5].action == 2 &&
	       events[5].character == '5');
}

static void check_soft_key(struct fplinux_ui_screen *canvas, unsigned int code,
			   int expected)
{
	struct fplinux_ui_key key = {
		.code = code,
		.pressed = true,
	};

	event_count = 0;
	fplinux_pm_canvas_key(NULL, canvas, &key, NULL);
	assert(!timer.paused);
	timer.callback(&timer);
	key.pressed = false;
	fplinux_pm_canvas_key(NULL, canvas, &key, NULL);
	assert(timer.paused && event_count == 3);
	assert(events[0].action == 1 && events[0].character == expected);
	assert(events[1].action == 3 && events[1].character == expected);
	assert(events[2].action == 2 && events[2].character == expected);
}

int main(void)
{
	struct fplinux_ui_screen *canvas = (struct fplinux_ui_screen *)&timer;

	check_soft_key(canvas, KEY_F13, -6);
	check_soft_key(canvas, KEY_F14, -7);
	motorola_soft_keys = true;
	check_soft_key(canvas, KEY_F13, 21);
	check_soft_key(canvas, KEY_F14, 22);
	event_count = 0;
	test_held_keys(canvas);
	fplinux_pm_keys_cleanup();
	puts("keys: soft-key codes, cancellation, digit aliases and focus reset");
	return 0;
}
