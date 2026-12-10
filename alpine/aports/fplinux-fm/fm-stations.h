/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_FM_STATIONS_H
#define FPLINUX_FM_STATIONS_H

#include <stdbool.h>
#include <stddef.h>

#include "fplinux-audio-radio.h"
#include <fplinux/fplinux-storage.h>

/* One entry per 0.1 MHz step across the whole FM band. */
#define FM_STATION_LIMIT FPLINUX_AUDIO_FM_CHANNEL_COUNT
#define FM_STATION_NAME_BYTES 81

struct fplinux_ui_prefs;

enum fm_arrow_mode {
	FM_ARROWS_STATIONS,
	FM_ARROWS_FREQUENCY,
};

struct fm_station {
	unsigned int frequency;
	/* A personal entry survives a scan that does not find it. */
	bool personal;
	char name[FM_STATION_NAME_BYTES];
};

struct fm_stations {
	struct fplinux_ui_prefs *prefs;
	unsigned int last_frequency;
	enum fm_arrow_mode arrows;
	bool first_scan_attempted;
	size_t count;
	struct fm_station items[FM_STATION_LIMIT];
};

bool fm_stations_open(struct fm_stations *stations, const char *app_id);
/* Keeps the old prefs if unpublished; a published save replaces and owns them. */
struct fplinux_storage_result fm_stations_save(struct fm_stations *stations);
void fm_stations_close(struct fm_stations *stations);

/* SIZE_MAX when the frequency is not in the sorted list. */
size_t fm_stations_find(const struct fm_stations *stations,
			unsigned int frequency);
/*
 * Inserts a frequency in order, or keeps the existing row. A personal insert
 * keeps its name; an automatic insert below the limit succeeds. Returns false
 * when the list is full.
 */
bool fm_stations_insert(struct fm_stations *stations, unsigned int frequency,
			const char *name, bool personal);
/* Deletes one row; false with EINVAL when the index is out of range. */
bool fm_stations_remove(struct fm_stations *stations, size_t index);
/*
 * A complete nonempty scan: personal rows stay, every non-personal row makes
 * way for the result, and a found personal frequency remains one row.
 */
void fm_stations_replace_scan(struct fm_stations *stations,
			      const unsigned int *frequencies, size_t count);

#endif
