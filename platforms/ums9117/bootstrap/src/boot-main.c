// SPDX-License-Identifier: GPL-2.0-only
/* Shared UMS9117 volatile RAM boot flow: stage, paint, verify, hand off. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "fplinux-handoff-protocol.h"
#include "generated/fplinux-bootstrap-display.h"
#include "generated/fplinux-bootstrap-identity.h"
#include "generated/fplinux-boot-layout.h"
#include "syscode.h"
#include "usbio.h"
#include "ums9117-bootstrap/boot-common.h"
#include "ums9117-bootstrap/boot-main.h"
#include "ums9117-bootstrap/bootstrap.h"

#if FPLINUX_BOOTSTRAP_DISPLAY_WIDTH
#include "fplinux-boot-screen/boot-screen.h"
#endif

#ifndef FPLINUX_BOOTSTRAP_RECORD_PREFIX
#error "generated bootstrap identity lacks FPLINUX_BOOTSTRAP_RECORD_PREFIX"
#endif

extern const unsigned char linux_initramfs_start[];
extern const unsigned char linux_initramfs_end[];

#if FPLINUX_BOOTSTRAP_DISPLAY_WIDTH
static struct fplinux_boot_screen boot_screen;
static struct ums9117_boot_canvas boot_canvas;

static uint16_t *const framebuffer =
	(uint16_t *)(uintptr_t)FPLINUX_BOOT_LAYOUT_FRAMEBUFFER_PHYS;
#endif

static void record_stage(uint32_t stage, const char *message)
{
	fprintf(stderr, "%s_LINUX_BOOTSTRAP event=stage stage=%lu message=%s\n",
		FPLINUX_BOOTSTRAP_RECORD_PREFIX, (unsigned long)stage, message);
}

#if FPLINUX_BOOTSTRAP_DISPLAY_WIDTH
static void show_failure(uint32_t code, const char *message)
{
	static const char instruction[] = ". Power off and try again.";
	char detail[FPLINUX_BOOT_SCREEN_STATUS_BYTES];
	size_t i = 0, j = 0;

	while (message[i] && i + sizeof(instruction) < sizeof(detail)) {
		detail[i] = message[i];
		++i;
	}
	while (instruction[j])
		detail[i++] = instruction[j++];
	detail[i] = '\0';
	fplinux_boot_screen_fail(&boot_screen, code, detail);
}
#endif

void ums9117_boot_fail(uint32_t code, const char *message)
{
	fprintf(stderr, "%s_LINUX_BOOTSTRAP event=error error=%lu message=%s\n",
		FPLINUX_BOOTSTRAP_RECORD_PREFIX, (unsigned long)code, message);
#if FPLINUX_BOOTSTRAP_DISPLAY_WIDTH
	show_failure(code, message);
#endif
	for (;;)
		;
}

static int enable_and_probe_sprd_timer(void)
{
	struct ums9117_bootstrap_timer_result timer;
	int timer_ok;

	ums9117_bootstrap_enable_timer_gates(NULL);
	timer_ok = ums9117_bootstrap_probe_timer(&timer);

	fprintf(stderr,
		"%s_SPRD_TIMER event=sample syscnt_before=%lu syscnt=%lu polls=%lu "
		"ctl_before=0x%08lx ctl=0x%08lx value=%lu shadow=%lu int=0x%08lx\n",
		FPLINUX_BOOTSTRAP_RECORD_PREFIX,
		(unsigned long)timer.syscnt_before,
		(unsigned long)timer.syscnt_after, timer.polls,
		(unsigned long)timer.ctl_before, (unsigned long)timer.ctl,
		(unsigned long)timer.value, (unsigned long)timer.shadow,
		(unsigned long)timer.int_status);

	return timer_ok;
}

static __attribute__((noreturn)) void
ums9117_boot_halt_without_transport(uint32_t code, const char *message)
{
#if FPLINUX_BOOTSTRAP_DISPLAY_WIDTH
	show_failure(code, message);
#else
	(void)code;
	(void)message;
#endif
	for (;;)
		;
}

static void prepare_usb_handoff(void)
{
	unsigned int channel = ums9117_bootstrap_prepare_usb_handoff();

	if (channel == FPLINUX_BOOT_USB_TX_DMA_CHANNEL)
		ums9117_boot_halt_without_transport(6, "USB DMA5 QUIESCE FAIL");
	if (channel == FPLINUX_BOOT_USB_RX_DMA_CHANNEL)
		ums9117_boot_halt_without_transport(7,
						    "USB DMA21 QUIESCE FAIL");
}

/*
 * Paint on the display that the bootstrap runtime initialized. A board without
 * a display reports its stages only through the host records.
 */
#if FPLINUX_BOOTSTRAP_DISPLAY_WIDTH
static void start_boot_screen(void)
{
	struct fplinux_status_canvas canvas = { 0 };

	/* Fresh RAM is noise; clear the whole region the LCDC may scan. */
	memset(framebuffer, 0, FPLINUX_BOOT_LAYOUT_FRAMEBUFFER_BYTES);
	boot_canvas.pixels = framebuffer;
	boot_canvas.width = sys_data.display.w1;
	boot_canvas.height = sys_data.display.h1;
	boot_canvas.stride = sys_data.display.w1;
	if (!ums9117_boot_canvas_valid(&boot_canvas))
		ums9117_boot_fail(1, "BAD DISPLAY SIZE");
	canvas.width = boot_canvas.width;
	canvas.height = boot_canvas.height;
	canvas.context = &boot_canvas;
	canvas.fill = ums9117_boot_canvas_fill_rect;
	canvas.present = ums9117_boot_canvas_present;

	sys_start();
	sys_framebuffer(boot_canvas.pixels);
	if (fplinux_boot_screen_init(&boot_screen, &canvas, true) != 0)
		ums9117_boot_fail(8, "BOOT SCREEN INIT FAIL");
}
#endif

static void load_initramfs(size_t dtb_bytes)
{
	enum ums9117_bootstrap_device_data_status status;
	size_t root_bytes = linux_initramfs_end - linux_initramfs_start;
	uint32_t arena = FPLINUX_BOOT_LAYOUT_INITRAMFS_ARENA_PHYS;
	uint32_t limit = FPLINUX_BOOT_LAYOUT_DTB_PHYS;
	unsigned char *device_data;
	size_t device_data_bytes;
	uint32_t root_end;
	uint32_t start;
	uint32_t end;

	if (!root_bytes || (root_bytes & 3U) || root_bytes > limit - arena)
		ums9117_boot_fail(11, "BAD INITRAMFS SIZE");

	status = ums9117_boot_session_load_device_data(
		(unsigned char *)(uintptr_t)(arena + root_bytes),
		limit - arena - root_bytes, &device_data, &device_data_bytes);
	if (status != UMS9117_BOOTSTRAP_DEVICE_DATA_OK)
		ums9117_boot_fail(11,
				  ums9117_bootstrap_device_data_error(status));

	/* Linux unpacks the initramfs and device data into the same root. */
	root_end = device_data ? (uint32_t)(uintptr_t)device_data : limit;
	start = root_end - root_bytes;
	end = root_end + device_data_bytes;
	memcpy((void *)(uintptr_t)start, linux_initramfs_start, root_bytes);
	ums9117_bootstrap_flush_dcache_range((void *)(uintptr_t)start,
					     end - start);
	if (!ums9117_boot_session_set_initrd(
		    (unsigned char *)(uintptr_t)FPLINUX_BOOT_LAYOUT_DTB_PHYS,
		    dtb_bytes, start, end))
		ums9117_boot_fail(11, "INITRAMFS DTB");
}

void ums9117_boot_main(const struct ums9117_boot_board *board)
{
	enum ums9117_bootstrap_session_status session_status;
	uint32_t ram_bytes = ums9117_bootstrap_ram_bytes();
	size_t zimage_bytes = ums9117_bootstrap_zimage_size();
	size_t dtb_bytes = ums9117_bootstrap_dtb_size();
	uint8_t session_id[FPLINUX_HANDOFF_SESSION_ID_BYTES];
	uint32_t flags;
	uint32_t personalized_flags;
	int has_display = board->display_width != 0;

	fprintf(stderr,
		"%s_LINUX_BOOTSTRAP event=stage stage=0 "
		"ram=0x%08lx zimage=%lu dtb=%lu message=BOARD INIT OK\n",
		FPLINUX_BOOTSTRAP_RECORD_PREFIX, (unsigned long)ram_bytes,
		(unsigned long)zimage_bytes, (unsigned long)dtb_bytes);

#if FPLINUX_BOOTSTRAP_DISPLAY_WIDTH
	if (has_display)
		start_boot_screen();
#endif
	/* The loader must have initialized exactly the board display, or none. */
	if (sys_data.display.w1 != board->display_width ||
	    sys_data.display.h1 != board->display_height)
		ums9117_boot_fail(1, "BAD DISPLAY SIZE");
	record_stage(1, has_display ? "DISPLAY OK" : "NO DISPLAY");

	if (!enable_and_probe_sprd_timer())
		ums9117_boot_fail(5, "SPRD TIMER FAIL");
	record_stage(2, "SPRD TIMER OK");

	if (ram_bytes < FPLINUX_BOOT_LAYOUT_RAM_REQUIRED_BYTES)
		ums9117_boot_fail(2, "INSUFFICIENT RAM");
	if (!zimage_bytes ||
	    zimage_bytes > FPLINUX_BOOT_LAYOUT_ZIMAGE_LIMIT_BYTES)
		ums9117_boot_fail(3, "BAD KERNEL SIZE");
	record_stage(3, "COPY KERNEL");
	ums9117_bootstrap_copy_zimage(FPLINUX_BOOT_LAYOUT_ZIMAGE_PHYS,
				      zimage_bytes);

	if (!dtb_bytes || dtb_bytes > FPLINUX_BOOT_LAYOUT_DTB_LIMIT_BYTES)
		ums9117_boot_fail(4, "BAD DTB SIZE");
	record_stage(4, "COPY DTB");
	ums9117_bootstrap_copy_dtb(FPLINUX_BOOT_LAYOUT_DTB_PHYS, dtb_bytes);
	record_stage(4, "SESSION VERIFY");
	session_status = ums9117_bootstrap_session_mode(&flags);
	if (session_status != UMS9117_BOOTSTRAP_SESSION_OK)
		ums9117_boot_fail(
			9, ums9117_bootstrap_session_error(session_status));
	record_stage(4, "COPY INITRAMFS");
	load_initramfs(dtb_bytes);
	record_stage(4, "INITRAMFS READY");
	session_status = ums9117_bootstrap_personalize_dtb(
		FPLINUX_BOOT_LAYOUT_DTB_PHYS, dtb_bytes, session_id,
		&personalized_flags);
	if (session_status != UMS9117_BOOTSTRAP_SESSION_OK)
		ums9117_boot_fail(
			9, ums9117_bootstrap_session_error(session_status));
	if (personalized_flags != flags)
		ums9117_boot_fail(9, "SESSION MODE");
	record_stage(4, "SESSION READY");

	record_stage(5, "PREPARE LINUX");
	if (!ums9117_bootstrap_exchange_handoff_ack(session_id))
		ums9117_boot_halt_without_transport(10, "HANDOFF ACK FAIL");

	prepare_usb_handoff();
	ums9117_bootstrap_cleanup_usb_dma_and_disconnect();
	ums9117_bootstrap_handoff_to_linux(FPLINUX_BOOT_LAYOUT_ZIMAGE_PHYS,
					   FPLINUX_BOOT_LAYOUT_DTB_PHYS);
}
