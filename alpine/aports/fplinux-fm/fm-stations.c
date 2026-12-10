/* SPDX-License-Identifier: GPL-2.0-only */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <fplinux/fplinux-ui-prefs.h>

#include "fm-stations.h"

static bool frequency_valid(unsigned int frequency)
{
	return frequency >= FPLINUX_AUDIO_FM_LOW_100KHZ &&
	       frequency <= FPLINUX_AUDIO_FM_HIGH_100KHZ;
}

static void slot_key(char *key, size_t capacity, size_t slot, const char *field)
{
	snprintf(key, capacity, "station.%zu.%s", slot, field);
}

static bool key_present(const struct fplinux_ui_prefs *prefs, const char *key)
{
	size_t length;

	if (fplinux_ui_prefs_get(prefs, key, NULL))
		return true;
	errno = 0;
	if (fplinux_ui_prefs_get_cbor(prefs, key, &length))
		return true;
	return errno != ENOENT;
}

size_t fm_stations_find(const struct fm_stations *stations,
			unsigned int frequency)
{
	size_t low = 0, high = stations->count;

	while (low < high) {
		size_t middle = low + (high - low) / 2;

		if (stations->items[middle].frequency < frequency)
			low = middle + 1;
		else
			high = middle;
	}
	return low < stations->count &&
			       stations->items[low].frequency == frequency ?
		       low :
		       SIZE_MAX;
}

static bool stations_valid(const struct fm_stations *stations)
{
	size_t i;

	if (stations->count > FM_STATION_LIMIT ||
	    (stations->last_frequency &&
	     !frequency_valid(stations->last_frequency)))
		return false;
	for (i = 0; i < stations->count; ++i) {
		if (!frequency_valid(stations->items[i].frequency) ||
		    !memchr(stations->items[i].name, '\0',
			    FM_STATION_NAME_BYTES) ||
		    (i && stations->items[i - 1].frequency >=
				  stations->items[i].frequency))
			return false;
	}
	return true;
}

/* Old profiles stored stations in insertion order; normalize them on read. */
static void sort_stations(struct fm_stations *stations)
{
	for (size_t i = 1; i < stations->count; ++i) {
		struct fm_station station = stations->items[i];
		size_t at = i;

		while (at &&
		       stations->items[at - 1].frequency > station.frequency) {
			stations->items[at] = stations->items[at - 1];
			--at;
		}
		stations->items[at] = station;
	}
}

bool fm_stations_insert(struct fm_stations *stations, unsigned int frequency,
			const char *name, bool personal)
{
	size_t at = 0;

	while (at < stations->count &&
	       stations->items[at].frequency < frequency)
		++at;

	if (!frequency_valid(frequency)) {
		errno = EINVAL;
		return false;
	}
	if (at < stations->count &&
	    stations->items[at].frequency == frequency) {
		struct fm_station *station = &stations->items[at];

		if (personal) {
			station->personal = true;
			if (name && name[0])
				snprintf(station->name, sizeof(station->name),
					 "%s", name);
		}
		return true;
	}
	if (stations->count == FM_STATION_LIMIT) {
		errno = ENOSPC;
		return false;
	}
	memmove(&stations->items[at + 1], &stations->items[at],
		(stations->count - at) * sizeof(stations->items[0]));
	stations->items[at] = (struct fm_station){
		.frequency = frequency,
		.personal = personal,
	};
	if (personal && name)
		snprintf(stations->items[at].name,
			 sizeof(stations->items[at].name), "%s", name);
	++stations->count;
	return true;
}

bool fm_stations_remove(struct fm_stations *stations, size_t index)
{
	if (index >= stations->count) {
		errno = EINVAL;
		return false;
	}
	memmove(&stations->items[index], &stations->items[index + 1],
		(stations->count - index - 1) * sizeof(stations->items[0]));
	--stations->count;
	memset(&stations->items[stations->count], 0,
	       sizeof(stations->items[0]));
	return true;
}

void fm_stations_replace_scan(struct fm_stations *stations,
			      const unsigned int *frequencies, size_t count)
{
	size_t write = 0;

	/* Personal rows keep their place; automatic rows make way for the scan. */
	for (size_t read = 0; read < stations->count; ++read) {
		if (stations->items[read].personal)
			stations->items[write++] = stations->items[read];
	}
	stations->count = write;
	for (size_t i = 0; i < count; ++i) {
		if (!frequency_valid(frequencies[i]))
			continue;
		if (fm_stations_find(stations, frequencies[i]) != SIZE_MAX)
			continue;
		if (!fm_stations_insert(stations, frequencies[i], NULL, false))
			break;
	}
}

bool fm_stations_open(struct fm_stations *stations, const char *app_id)
{
	struct fplinux_ui_prefs *prefs;
	long long last, count, frequency, arrows, attempted, personal;
	const char *name;
	char key[32];
	size_t i;

	memset(stations, 0, sizeof(*stations));
	prefs = fplinux_ui_prefs_open(app_id);
	if (!prefs)
		return false;
	last = fplinux_ui_prefs_get_int_strict(prefs, "last_frequency", -1);
	count = fplinux_ui_prefs_get_int_strict(prefs, "station_count", -1);
	arrows = fplinux_ui_prefs_get_int_range(prefs, "arrow_mode", 0, 0, 1);
	attempted = fplinux_ui_prefs_get_int_range(
		prefs, "first_scan_attempted", 0, 0, 1);
	if (last == -1 && !key_present(prefs, "last_frequency"))
		last = 0;
	if (count == -1 && !key_present(prefs, "station_count"))
		count = 0;
	if (last < 0 || last > FPLINUX_AUDIO_FM_HIGH_100KHZ || count < 0 ||
	    count > FM_STATION_LIMIT)
		goto invalid;
	stations->last_frequency = (unsigned int)last;
	stations->count = (size_t)count;
	stations->arrows = arrows == 1 ? FM_ARROWS_FREQUENCY :
					 FM_ARROWS_STATIONS;
	stations->first_scan_attempted = attempted == 1;
	for (i = 0; i < stations->count; ++i) {
		slot_key(key, sizeof(key), i, "frequency");
		frequency = fplinux_ui_prefs_get_int_strict(prefs, key, -1);
		if (frequency < FPLINUX_AUDIO_FM_LOW_100KHZ ||
		    frequency > FPLINUX_AUDIO_FM_HIGH_100KHZ)
			goto invalid;
		stations->items[i].frequency = (unsigned int)frequency;
		/*
		 * A profile written before personal entries existed holds only
		 * explicit saves, so an absent flag means personal.
		 */
		slot_key(key, sizeof(key), i, "personal");
		personal = fplinux_ui_prefs_get_int_range(prefs, key, -1, 0, 1);
		if (personal < 0 && key_present(prefs, key))
			goto invalid;
		stations->items[i].personal = personal != 0;
		slot_key(key, sizeof(key), i, "name");
		name = fplinux_ui_prefs_get(prefs, key, NULL);
		if (!name) {
			if (key_present(prefs, key))
				goto invalid;
			continue;
		}
		if (strlen(name) >= FM_STATION_NAME_BYTES)
			goto invalid;
		memcpy(stations->items[i].name, name, strlen(name) + 1);
	}
	sort_stations(stations);
	if (!stations_valid(stations))
		goto invalid;
	stations->prefs = prefs;
	return true;

invalid:
	fplinux_ui_prefs_close(prefs);
	memset(stations, 0, sizeof(*stations));
	errno = EINVAL;
	return false;
}

struct fplinux_storage_result fm_stations_save(struct fm_stations *stations)
{
	struct fplinux_ui_prefs *candidate;
	struct fplinux_storage_result result = {
		.state = FPLINUX_STORAGE_UNPUBLISHED,
	};
	char key[32];
	size_t i;

	if (!stations->prefs) {
		result.error = EIO;
		return result;
	}
	if (!stations_valid(stations)) {
		result.error = EINVAL;
		return result;
	}
	candidate = fplinux_ui_prefs_copy(stations->prefs);
	if (!candidate) {
		result.error = errno ? errno : EIO;
		return result;
	}
	if (!fplinux_ui_prefs_set_int(candidate, "last_frequency",
				      stations->last_frequency) ||
	    !fplinux_ui_prefs_set_int(candidate, "station_count",
				      stations->count) ||
	    !fplinux_ui_prefs_set_int(candidate, "arrow_mode",
				      stations->arrows) ||
	    !fplinux_ui_prefs_set_int(candidate, "first_scan_attempted",
				      stations->first_scan_attempted))
		goto fail;
	for (i = 0; i < FM_STATION_LIMIT; ++i) {
		slot_key(key, sizeof(key), i, "frequency");
		if (i < stations->count) {
			if (!fplinux_ui_prefs_set_int(
				    candidate, key,
				    stations->items[i].frequency))
				goto fail;
		} else if (!fplinux_ui_prefs_remove(candidate, key)) {
			goto fail;
		}
		slot_key(key, sizeof(key), i, "name");
		if (i < stations->count && stations->items[i].name[0]) {
			if (!fplinux_ui_prefs_set(candidate, key,
						  stations->items[i].name))
				goto fail;
		} else if (!fplinux_ui_prefs_remove(candidate, key)) {
			goto fail;
		}
		slot_key(key, sizeof(key), i, "personal");
		if (i < stations->count) {
			if (!fplinux_ui_prefs_set_int(
				    candidate, key,
				    stations->items[i].personal))
				goto fail;
		} else if (!fplinux_ui_prefs_remove(candidate, key)) {
			goto fail;
		}
	}
	result = fplinux_ui_prefs_save(candidate);
	if (result.state == FPLINUX_STORAGE_UNPUBLISHED) {
		fplinux_ui_prefs_close(candidate);
	} else {
		fplinux_ui_prefs_close(stations->prefs);
		stations->prefs = candidate;
	}
	return result;

fail:
	result.error = errno ? errno : EIO;
	fplinux_ui_prefs_close(candidate);
	return result;
}

void fm_stations_close(struct fm_stations *stations)
{
	fplinux_ui_prefs_close(stations->prefs);
	stations->prefs = NULL;
}
