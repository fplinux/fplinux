/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef FPLINUX_UI_PREFS_H
#define FPLINUX_UI_PREFS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "fplinux-storage.h"

/*
 * Application preferences in the file "preferences" of the application's
 * state directory. Changes stay in memory until
 * fplinux_ui_prefs_save() replaces the file atomically. Keys use ASCII
 * letters, digits, '.', '_' and '-' (at most 63 bytes). Values include UTF-8
 * text of at most 65535 bytes, integers, booleans and structured CBOR records.
 * Text may contain line breaks.
 */
struct fplinux_ui_prefs;

/* Returns an owned per-application XDG state directory, creating it mode 0700. */
bool fplinux_ui_state_dir(const char *app_id, char *path, size_t capacity);

/* A missing file opens empty; NULL with errno on an unreadable or invalid file. */
struct fplinux_ui_prefs *fplinux_ui_prefs_open(const char *app_id);
/*
 * Open per-program preferences by the runtime's lowercase SHA-256 identity.
 * Directories are created only on save.
 */
struct fplinux_ui_prefs *
fplinux_ui_program_prefs_open(const char *app_id, const char *identity_key);
/*
 * Opens "preferences" in an explicit private directory without the UI runtime.
 * A missing directory opens empty without creating it. An existing directory
 * must belong to the effective user and allow no group or other access.
 * Reading never changes its permissions. The caller owns the choice of
 * directory and serializes writers, just as with fplinux_ui_prefs_open().
 */
struct fplinux_ui_prefs *fplinux_ui_prefs_open_directory(const char *directory);
/*
 * Creates an owned candidate for editing several keys as one action, or
 * returns NULL with errno. The copy keeps changes and pending synchronization.
 * The owner keeps one writer for the file and replaces its original object
 * only after all edits to the candidate succeed.
 */
struct fplinux_ui_prefs *
fplinux_ui_prefs_copy(const struct fplinux_ui_prefs *prefs);
/* Frees the preferences without saving. NULL is accepted. */
void fplinux_ui_prefs_close(struct fplinux_ui_prefs *prefs);

/* Integers and booleans are also readable as decimal text. A returned value
 * is valid until the key is set or removed. */
const char *fplinux_ui_prefs_get(const struct fplinux_ui_prefs *prefs,
				 const char *key, const char *fallback);
long long fplinux_ui_prefs_get_int(const struct fplinux_ui_prefs *prefs,
				   const char *key, long long fallback);
/* Only a stored integer is accepted; text and booleans return fallback. */
long long fplinux_ui_prefs_get_int_strict(const struct fplinux_ui_prefs *prefs,
					  const char *key, long long fallback);
/* Missing, invalid and out-of-range values read as fallback. Bounds inclusive. */
long long fplinux_ui_prefs_get_int_range(const struct fplinux_ui_prefs *prefs,
					 const char *key, long long fallback,
					 long long minimum, long long maximum);
/* Accepts booleans and values that read as the integers 0 or 1. */
bool fplinux_ui_prefs_get_bool(const struct fplinux_ui_prefs *prefs,
			       const char *key, bool fallback);
bool fplinux_ui_prefs_set(struct fplinux_ui_prefs *prefs, const char *key,
			  const char *value);
bool fplinux_ui_prefs_set_int(struct fplinux_ui_prefs *prefs, const char *key,
			      long long value);
bool fplinux_ui_prefs_set_bool(struct fplinux_ui_prefs *prefs, const char *key,
			       bool value);
/*
 * Structured values are definite-length CBOR arrays or maps of at most 65535
 * encoded bytes. The caller owns their schema. Get borrows bytes until the key
 * changes; NULL sets errno to ENOENT for a missing key or EINVAL for a bad type.
 */
const uint8_t *fplinux_ui_prefs_get_cbor(const struct fplinux_ui_prefs *prefs,
					 const char *key, size_t *length);
bool fplinux_ui_prefs_set_cbor(struct fplinux_ui_prefs *prefs, const char *key,
			       const uint8_t *data, size_t length);
bool fplinux_ui_prefs_remove(struct fplinux_ui_prefs *prefs, const char *key);

/*
 * Creates missing directories, makes the private application directory mode
 * 0700, then writes, syncs and renames a mode-0600 temporary file. A published
 * but unsynchronized save remains pending: an unchanged retry completes its
 * synchronization without replacing the file again. Errors preserve errno;
 * only DURABLE confirms the current values. Closing discards pending state.
 */
struct fplinux_storage_result
fplinux_ui_prefs_save(struct fplinux_ui_prefs *prefs);

#endif
