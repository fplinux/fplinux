/* SPDX-License-Identifier: GPL-2.0-only */
#include <stdio.h>

#include <linux/kernel.h>

#include "ums9117-drm.h"
#include "fplinux-ums9117-panel-matches.h"

static void print_commands(const struct ums9117_drm_command *commands,
			   size_t count)
{
	size_t index, byte;

	if (!commands) {
		printf("none/%zu\n", count);
		return;
	}
	for (index = 0; index < count; index++) {
		printf("%02x/%u/%u/", commands[index].command,
		       commands[index].length, commands[index].delay_ms);
		for (byte = 0; byte < commands[index].length; byte++)
			printf("%02x", commands[index].data[byte]);
		putchar(' ');
	}
	putchar('\n');
}

static void print_panel(const struct of_device_id *match)
{
	static const char *const transports[] = {
		[UMS9117_DRM_TRANSPORT_SPI1] = "SPI",
		[UMS9117_DRM_TRANSPORT_LCM_DBI] = "DBI",
	};
	static const char *const spi_modes[] = {
		[UMS9117_DRM_SPI_9BIT] = "9bit",
		[UMS9117_DRM_SPI_RAW16] = "raw16",
		[UMS9117_DRM_SPI_DUAL_DATA] = "dual-data",
	};
	const struct ums9117_drm_profile *profile = match->data;

	printf("%s %s %u %u %s %s\n", match->compatible, profile->name,
	       profile->width, profile->height, transports[profile->transport],
	       spi_modes[profile->spi_mode]);
	printf("%u %u %u %u %u %u %u %u %x %x\n", profile->reset_phase_ms,
	       profile->reset_release_ms, profile->wake_reset_phase_ms,
	       profile->display_off_ms, profile->sleep_in_ms,
	       profile->sleep_out_ms, profile->spi_frame_clock_divider,
	       profile->spi_init_clock_divider, profile->lcdc_ctrl_set,
	       profile->lcdc_ctrl_clear);
	print_commands(profile->init, profile->init_count);
	print_commands(profile->init_finish, profile->init_finish_count);
	print_commands(profile->wake_finish, profile->wake_finish_count);
}

int main(void)
{
	size_t index;

	for (index = 0; index < ARRAY_SIZE(ums9117_drm_of_match); index++) {
		const struct of_device_id *match = &ums9117_drm_of_match[index];

		if (match->name[0] || match->type[0])
			return 1;
		if (!match->data && !match->compatible[0]) {
			puts("end");
			continue;
		}
		if (!match->data || !match->compatible[0])
			return 1;
		print_panel(match);
	}
	return 0;
}
