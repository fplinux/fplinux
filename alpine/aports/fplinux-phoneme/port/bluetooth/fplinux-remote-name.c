/* SPDX-License-Identifier: GPL-2.0-only */
#include "fplinux-remote-name.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct remote_name_entry {
	char address[FPLINUX_REMOTE_NAME_ADDRESS_BYTES];
	char name[FPLINUX_REMOTE_NAME_NAME_BYTES];
	bool used;
	bool live;
};

struct fplinux_remote_name_cache {
	struct remote_name_entry entries[FPLINUX_REMOTE_NAME_ENTRIES];
	size_t used;
	size_t next;
};

static bool
normalize_address(const char *address,
		  char normalized[FPLINUX_REMOTE_NAME_ADDRESS_BYTES])
{
	size_t used = 0;

	if (!address)
		return false;
	for (const char *at = address; *at; ++at) {
		if (*at == ':')
			continue;
		if (!((*at >= '0' && *at <= '9') ||
		      (*at >= 'A' && *at <= 'F') ||
		      (*at >= 'a' && *at <= 'f')) ||
		    used == 12)
			return false;
		normalized[used++] = *at >= 'a' && *at <= 'f' ?
					     (char)(*at - 'a' + 'A') :
					     *at;
	}
	if (used != 12)
		return false;
	normalized[12] = '\0';
	return true;
}

struct fplinux_remote_name_cache *fplinux_remote_name_cache_new(void)
{
	return calloc(1, sizeof(struct fplinux_remote_name_cache));
}

void fplinux_remote_name_cache_free(struct fplinux_remote_name_cache *cache)
{
	free(cache);
}

void fplinux_remote_name_cache_clear(struct fplinux_remote_name_cache *cache)
{
	if (!cache)
		return;
	memset(cache, 0, sizeof(*cache));
}

static struct remote_name_entry *
find_entry(struct fplinux_remote_name_cache *cache, const char *address)
{
	for (size_t i = 0; i < cache->used; ++i)
		if (cache->entries[i].used &&
		    !strcmp(cache->entries[i].address, address))
			return &cache->entries[i];
	return NULL;
}

bool fplinux_remote_name_cache_lookup(
	const struct fplinux_remote_name_cache *cache, const char *address,
	const char **name)
{
	char normalized[FPLINUX_REMOTE_NAME_ADDRESS_BYTES];

	if (!cache || !name || !normalize_address(address, normalized))
		return false;
	for (size_t i = 0; i < cache->used; ++i) {
		const struct remote_name_entry *entry = &cache->entries[i];

		if (entry->used && !strcmp(entry->address, normalized)) {
			*name = entry->name;
			return true;
		}
	}
	return false;
}

static bool store_name(struct fplinux_remote_name_cache *cache,
		       const char *address, const char *name, bool live)
{
	struct remote_name_entry *entry;
	char normalized[FPLINUX_REMOTE_NAME_ADDRESS_BYTES];

	if (!cache || !name || !normalize_address(address, normalized) ||
	    strlen(name) >= FPLINUX_REMOTE_NAME_NAME_BYTES)
		return false;

	entry = find_entry(cache, normalized);
	if (!entry) {
		if (cache->used < FPLINUX_REMOTE_NAME_ENTRIES) {
			entry = &cache->entries[cache->used++];
		} else {
			entry = &cache->entries[cache->next];
			cache->next =
				(cache->next + 1) % FPLINUX_REMOTE_NAME_ENTRIES;
		}
	}
	snprintf(entry->address, sizeof(entry->address), "%s", normalized);
	snprintf(entry->name, sizeof(entry->name), "%s", name);
	entry->used = true;
	entry->live = live;
	return true;
}

bool fplinux_remote_name_cache_store(struct fplinux_remote_name_cache *cache,
				     const char *address, const char *name)
{
	return store_name(cache, address, name, false);
}

bool fplinux_remote_name_cache_store_live(
	struct fplinux_remote_name_cache *cache, const char *address,
	const char *name)
{
	return store_name(cache, address, name, true);
}

bool fplinux_remote_name_cache_is_live(
	const struct fplinux_remote_name_cache *cache, const char *address)
{
	char normalized[FPLINUX_REMOTE_NAME_ADDRESS_BYTES];

	if (!cache || !normalize_address(address, normalized))
		return false;
	for (size_t i = 0; i < cache->used; ++i) {
		const struct remote_name_entry *entry = &cache->entries[i];

		if (entry->used && !strcmp(entry->address, normalized))
			return entry->live;
	}
	return false;
}

enum fplinux_remote_name_decision
fplinux_remote_name_decide(bool always_ask, bool cache_known,
			   const char *cached_name, bool live_checked,
			   bool live_known, const char *live_name, bool powered,
			   const char **name)
{
	if (name)
		*name = NULL;

	if (!always_ask && cache_known && cached_name) {
		if (name)
			*name = cached_name;
		return FPLINUX_REMOTE_NAME_NAME;
	}
	if (!live_checked)
		return FPLINUX_REMOTE_NAME_NEED_ADAPTER;
	if (!always_ask && live_known && live_name) {
		if (name)
			*name = live_name;
		return FPLINUX_REMOTE_NAME_NAME;
	}
	if (!powered)
		return FPLINUX_REMOTE_NAME_RADIO_OFF;
	return FPLINUX_REMOTE_NAME_RESOLVE;
}
