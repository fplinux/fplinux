/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_REMOTE_NAME_H
#define FPLINUX_REMOTE_NAME_H

#include <stdbool.h>
#include <stddef.h>

#define FPLINUX_REMOTE_NAME_ADDRESS_BYTES 13
#define FPLINUX_REMOTE_NAME_NAME_BYTES 256
#define FPLINUX_REMOTE_NAME_ENTRIES 64

/*
 * Bounded per-VM cache of known remote names.  Only Device1.Name or an
 * owner-safe resolver result may be stored; Device1.Alias is a local override
 * and must never enter this cache.  An empty name is a valid known result.
 * A stored name is live after a resolver or Device1.Name change signal and
 * inventory-only after a snapshot parse.
 */
struct fplinux_remote_name_cache;

struct fplinux_remote_name_cache *fplinux_remote_name_cache_new(void);
void fplinux_remote_name_cache_free(struct fplinux_remote_name_cache *cache);
void fplinux_remote_name_cache_clear(struct fplinux_remote_name_cache *cache);
/* Returns a borrowed name, including the empty string, until the next store. */
bool fplinux_remote_name_cache_lookup(
	const struct fplinux_remote_name_cache *cache, const char *address,
	const char **name);
/* False for an invalid address or an over-long name.  An inventory snapshot
 * store marks the entry as not live. */
bool fplinux_remote_name_cache_store(struct fplinux_remote_name_cache *cache,
				     const char *address, const char *name);
/* A resolver result or a Device1.Name change signal: newer than an inventory
 * snapshot and protected from replacement by one. */
bool fplinux_remote_name_cache_store_live(
	struct fplinux_remote_name_cache *cache, const char *address,
	const char *name);
/* True only for a cached live entry, not an inventory snapshot. */
bool fplinux_remote_name_cache_is_live(
	const struct fplinux_remote_name_cache *cache, const char *address);

enum fplinux_remote_name_decision {
	/* *name is the known name; it may be empty. */
	FPLINUX_REMOTE_NAME_NAME,
	/* Contact the private BlueZ resolver. */
	FPLINUX_REMOTE_NAME_RESOLVE,
	/* A resolver reply says the runtime has no owner-safe path. */
	FPLINUX_REMOTE_NAME_UNSUPPORTED,
	/* A present adapter is powered off; the caller shows the notice. */
	FPLINUX_REMOTE_NAME_RADIO_OFF,
	/* No cache hit yet; read the adapter inventory and decide again. */
	FPLINUX_REMOTE_NAME_NEED_ADAPTER,
};

/*
 * async resolver contract.
 *
 * alwaysAsk=false may use the cache or a known Device1.Name.  alwaysAsk=true
 * never returns either one.  A cache hit is decided before any adapter/radio
 * access.  The second call (live_checked=true) decides the live inventory; a
 * powered adapter with no known name returns RESOLVE.
 */
enum fplinux_remote_name_decision
fplinux_remote_name_decide(bool always_ask, bool cache_known,
			   const char *cached_name, bool live_checked,
			   bool live_known, const char *live_name, bool powered,
			   const char **name);

#endif
