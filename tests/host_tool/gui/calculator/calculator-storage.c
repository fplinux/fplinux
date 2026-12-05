/* SPDX-License-Identifier: GPL-2.0-only */
#include "calculator.h"
#include "fplinux-ui-prefs.h"

#include <assert.h>
#include <string.h>

int main(int argc, char **argv)
{
	struct fplinux_ui_prefs *prefs;
	struct fplinux_calculator calculator = { 0 }, restored;
	uint8_t encoded[FPLINUX_CALCULATOR_SAVE_BYTES];
	const uint8_t *saved;
	size_t length;

	assert(argc == 2);
	prefs = fplinux_ui_prefs_open_directory(argv[1]);
	assert(prefs);
	assert(!fplinux_ui_prefs_get_cbor(prefs, "state", &length));
	for (const char *key = "12.5+3."; *key; ++key)
		fplinux_calculator_input(&calculator, *key);
	length = fplinux_calculator_save(&calculator, encoded, sizeof(encoded));
	assert(length &&
	       fplinux_ui_prefs_set_cbor(prefs, "state", encoded, length));
	assert(fplinux_ui_prefs_set(prefs, "note", "first\nsecond"));
	assert(fplinux_ui_prefs_save(prefs).state == FPLINUX_STORAGE_DURABLE);
	fplinux_ui_prefs_close(prefs);

	prefs = fplinux_ui_prefs_open_directory(argv[1]);
	assert(prefs);
	saved = fplinux_ui_prefs_get_cbor(prefs, "state", &length);
	assert(saved && fplinux_calculator_restore(&restored, saved, length));
	assert(restored.operation == '+' && restored.accumulator == 12.5);
	assert(!strcmp(restored.entry, "3."));
	assert(!strcmp(fplinux_ui_prefs_get(prefs, "note", ""),
		       "first\nsecond"));
	fplinux_ui_prefs_close(prefs);
	return 0;
}
