/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* LVGL-free editing state of the runtime text field; not installed. */

#ifndef FPLINUX_UI_TEXT_MODEL_H
#define FPLINUX_UI_TEXT_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "fplinux-text-input.h"

/* Linux KEY_CNT: keypad codes are tracked below this value. */
#define FPLINUX_UI_TEXT_MODEL_KEY_COUNT 0x300U

/* One keypad event; code is a Linux KEY_* value. */
struct fplinux_ui_text_model_key {
	unsigned int code;
	bool pressed;
};

enum fplinux_ui_text_model_result {
	FPLINUX_UI_TEXT_MODEL_IGNORED,
	FPLINUX_UI_TEXT_MODEL_CONSUMED,
	/* Multi-line Up/Down: the caller moves the caret by a visual line. */
	FPLINUX_UI_TEXT_MODEL_LINE_UP,
	FPLINUX_UI_TEXT_MODEL_LINE_DOWN,
};

/*
 * What the field takes. Every type but ANY types digits at once and shows
 * "123"; # does not change the mode there.
 */
enum fplinux_ui_text_model_type {
	/* Multi-tap letters, modes, symbols and digits. */
	FPLINUX_UI_TEXT_MODEL_ANY,
	/* An optional leading minus, toggled by *, and digits. */
	FPLINUX_UI_TEXT_MODEL_NUMERIC,
	/*
	 * NUMERIC with one decimal separator: * types it, a second * within
	 * the multi-tap timeout takes it back and toggles the minus instead,
	 * and * toggles the minus once the number has a separator.
	 */
	FPLINUX_UI_TEXT_MODEL_DECIMAL,
	/* Digits; * cycles * + p w by multi-tap; # types #; holding 0 types +. */
	FPLINUX_UI_TEXT_MODEL_PHONE,
};

struct fplinux_ui_text_model {
	/* Committed UTF-8 text and the caret as a byte offset into it. */
	char *text;
	size_t length;
	size_t cursor;
	/* Unicode code points in text; the limit counts these. */
	size_t characters;
	/* The text as shown: committed text with the pending character. */
	char *display;
	size_t capacity;
	size_t limit;
	bool multiline;
	bool focused;
	/* Shared modes, composition, physical holds and symbol selection. */
	struct fplinux_text_input input;
	enum fplinux_ui_text_model_type type;
	/* The DECIMAL separator, '.' or ','. */
	char separator;
	/* The separator that * typed, which a quick second * takes back. */
	bool separator_typed;
	unsigned int separator_revision;
	uint64_t separator_ms;
	bool password;
	char *masked;
	size_t masked_capacity;
	/* A committed hold digit just before the caret is briefly readable. */
	uint64_t held_digit_visible_until_ms;
	/* A typed 0 in PHONE waits for its field-specific replacement by +. */
	bool phone_zero_held;
	uint64_t phone_zero_ms;
	/*
	 * Read-only (UNEDITABLE): presses are left to the caller, the status
	 * is empty and the picker stays closed; the text can still be set.
	 */
	bool read_only;
	/* Releases of consumed presses are consumed too. */
	unsigned char consumed[FPLINUX_UI_TEXT_MODEL_KEY_COUNT / 8];
	bool dirty;
	/* Incremented on every visible change. */
	unsigned int revision;
};

/*
 * limit counts code points, 0 for none; the UTF-8 buffers grow as needed.
 * The input languages come from the language files in directory with the
 * preferred input language first; the first
 * mode is the sentence case of the first language.
 */
bool fplinux_ui_text_model_init(struct fplinux_ui_text_model *model,
				bool multiline, size_t limit,
				const char *directory,
				const char *input_language);
void fplinux_ui_text_model_cleanup(struct fplinux_ui_text_model *model);

enum fplinux_ui_text_model_result
fplinux_ui_text_model_key(struct fplinux_ui_text_model *model,
			  const struct fplinux_ui_text_model_key *key,
			  uint64_t now_ms);
/* Runs the input and password masking deadlines due at now_ms. */
void fplinux_ui_text_model_tick(struct fplinux_ui_text_model *model,
				uint64_t now_ms);
/* Stops phone gestures without committing or replacing pending text. */
void fplinux_ui_text_model_cancel_held(struct fplinux_ui_text_model *model);
/* Returns false when nothing is scheduled. */
bool fplinux_ui_text_model_deadline(const struct fplinux_ui_text_model *model,
				    uint64_t *deadline_ms);
/*
 * Fails with E2BIG above the limit, or EINVAL for a newline in one line or a
 * text that the type does not take. A DECIMAL field takes '.' or ',' as the
 * separator and stores its own.
 */
bool fplinux_ui_text_model_set_text(struct fplinux_ui_text_model *model,
				    const char *text);
/*
 * Commits pending input and selects the type and, for DECIMAL, the separator
 * ('.' or ','). ANY returns to the first mode. An unknown type or separator
 * fails with EINVAL before changing the model. Text that does not suit the
 * type fails with EINVAL after pending input is committed; the type stays.
 */
bool fplinux_ui_text_model_set_type(struct fplinux_ui_text_model *model,
				    enum fplinux_ui_text_model_type type,
				    char separator);
/* Editable ANY fields support these selections, even under a menu. */
const struct fplinux_text_input *
fplinux_ui_text_model_input(const struct fplinux_ui_text_model *model);
bool fplinux_ui_text_model_set_input_mode(struct fplinux_ui_text_model *model,
					  enum fplinux_text_input_mode mode);
bool fplinux_ui_text_model_set_input_language(
	struct fplinux_ui_text_model *model, const char *code);
/* A password leaves out the sentence-case modes, so nothing is capitalized. */
void fplinux_ui_text_model_set_password(struct fplinux_ui_text_model *model,
					bool password);
/* Unfocusing commits pending input, closes the picker and stops repeats. */
void fplinux_ui_text_model_set_focused(struct fplinux_ui_text_model *model,
				       bool focused);
/* Cancel without insertion when the picker view could not be created. */
void fplinux_ui_text_model_cancel_picker(struct fplinux_ui_text_model *model);
/* Columns of the symbol grid; 0 selects the shared default. */
void fplinux_ui_text_model_set_picker_columns(
	struct fplinux_ui_text_model *model, unsigned int columns);
/*
 * Read-only commits pending input, closes the picker and stops repeats; from
 * then on every press is ignored and not consumed, so that the caller can
 * use it. The release of a press consumed before stays consumed.
 */
void fplinux_ui_text_model_set_read_only(struct fplinux_ui_text_model *model,
					 bool read_only);
/* Moves the caret to a character index of the display text. */
void fplinux_ui_text_model_set_caret(struct fplinux_ui_text_model *model,
				     size_t index);

bool fplinux_ui_text_model_is_empty(const struct fplinux_ui_text_model *model);
/*
 * Whether OK and Enter start a new line: only in an editable multi-line field
 * of ANY. Elsewhere they are ignored, after committing pending input.
 */
bool fplinux_ui_text_model_takes_newline(
	const struct fplinux_ui_text_model *model);
/*
 * The text to draw, with password masking except for a pending character
 * or a briefly visible hold digit. Character indices match.
 */
const char *
fplinux_ui_text_model_view(const struct fplinux_ui_text_model *model);
/* Character index of the caret in the display text, after a pending one. */
size_t fplinux_ui_text_model_caret(const struct fplinux_ui_text_model *model);
/* Character index of the pending character in the display text. */
bool fplinux_ui_text_model_pending(const struct fplinux_ui_text_model *model,
				   size_t *index);
const char *
fplinux_ui_text_model_indicator(const struct fplinux_ui_text_model *model);
/*
 * The indicator, followed by "used/limit" characters when there is a limit;
 * empty for a read-only field.
 */
void fplinux_ui_text_model_status(const struct fplinux_ui_text_model *model,
				  char *status, size_t size);

#endif
