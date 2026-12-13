/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef FPLINUX_UI_SCREEN_H
#define FPLINUX_UI_SCREEN_H

#include <stdbool.h>
#include <stddef.h>
#include <time.h>

#include "fplinux-ui.h"
#include "fplinux-ui-text.h"

/*
 * High-level screens and commands.
 *
 * An application describes screens (List, Form, TextBox, Alert or Canvas)
 * and attaches typed commands to them. The runtime draws the title band and
 * the content, moves focus, scrolls, and assigns commands to the keys so that
 * every application behaves alike:
 *
 *   right soft key  the first BACK, CANCEL, EXIT or STOP command by priority;
 *   OK              the focused element's own action (open, select, mark,
 *                   edit), otherwise the first OK command;
 *   left soft key   an explicitly direct command when it is the only
 *                   remaining action, or "Options" for additional commands.
 *
 * Legends follow the assignment and never repeat. While the stack holds a
 * screen, the runtime handles every key for it: the application receives
 * commands and item changes, not key events, except through a screen key
 * filter or a Canvas key handler. VISIBILITY and CLOSE events still reach the fplinux_ui_open()
 * callback. A successful constructor registers its screen with the runtime,
 * including before navigation and after a refused navigation. The runtime
 * deletes a screen when it is popped or replaced, and every remaining
 * screen at close. The launcher's base
 * Canvas keeps its system bars visible behind ordinary screens.
 */
struct fplinux_ui_screen;

enum fplinux_ui_input_action {
	FPLINUX_UI_INPUT_LETTERS,
	FPLINUX_UI_INPUT_DIGITS,
	FPLINUX_UI_INPUT_LANGUAGE,
};

typedef void (*fplinux_ui_input_change_cb)(enum fplinux_ui_input_action action,
					   const char *language, void *context);

#define FPLINUX_UI_INPUT_LANGUAGE_MAX 8U

struct fplinux_ui_input_language {
	const char *code;
	const char *name;
};

struct fplinux_ui_input_menu_view {
	bool numeric;
	size_t current_language;
	const struct fplinux_ui_input_language *languages;
	size_t language_count;
};

/*
 * Opens Input for the active screen. A choice closes the menu before the
 * callback. The language code is supplied only for FPLINUX_UI_INPUT_LANGUAGE
 * and is valid during the callback. The view and its strings are copied.
 * Supply one to FPLINUX_UI_INPUT_LANGUAGE_MAX languages, each with a two-
 * or three-letter code and a native name shorter than 64 bytes. Back
 * restores the originating Options when still available.
 */
bool fplinux_ui_open_input_menu(struct fplinux_ui *ui,
				const struct fplinux_ui_input_menu_view *view,
				fplinux_ui_input_change_cb change,
				void *context);

enum fplinux_ui_command_type {
	FPLINUX_UI_COMMAND_BACK,
	FPLINUX_UI_COMMAND_CANCEL,
	FPLINUX_UI_COMMAND_EXIT,
	FPLINUX_UI_COMMAND_STOP,
	FPLINUX_UI_COMMAND_OK,
	FPLINUX_UI_COMMAND_ITEM,
	FPLINUX_UI_COMMAND_SCREEN,
	FPLINUX_UI_COMMAND_HELP,
};

/*
 * id is the application's; lower priority numbers come first and ties keep
 * the order of addition.
 * A NULL label uses the type's word in the system language
 * (Back, Cancel, Exit, Stop, OK, Help); ITEM and SCREEN commands need one.
 * Labels are printable text shorter than 128 bytes. HELP always goes to the
 * options menu. While the right soft key is Clear for a text field holding
 * text, its displaced back-type command remains available in Options; it
 * returns to the right key when the text is empty or focus moves.
 */
struct fplinux_ui_command {
	int id;
	enum fplinux_ui_command_type type;
	const char *label;
	int priority;
	/*
	 * Optional image shown in Options, such as a row-sized system glyph.
	 * NULL uses the type's standard glyph for Back, Cancel, Exit, Stop, OK
	 * and Help; ITEM and SCREEN have no default. Supply an image when a
	 * custom label gives the action another meaning, such as Play or Clear.
	 */
	const void *icon;
	/*
	 * Place an otherwise unassigned action directly on the left when it
	 * is the only extra action. HELP remains in Options.
	 */
	bool direct;
	/* Keep a back-type action on the right and offer Clear separately. */
	bool keep_right_on_clear;
};

/* An implicit List reports OK on a row with this reserved command id. */
#define FPLINUX_UI_SELECT_COMMAND (-2)

typedef void (*fplinux_ui_command_cb)(struct fplinux_ui *ui,
				      struct fplinux_ui_screen *screen,
				      int command_id, void *context);
/* A form item or list row changed by the user; index identifies it. */
typedef void (*fplinux_ui_change_cb)(struct fplinux_ui *ui,
				     struct fplinux_ui_screen *screen,
				     size_t index, void *context);

/* Labels are copied. Adding a command id twice replaces it. */
bool fplinux_ui_screen_add_command(struct fplinux_ui_screen *screen,
				   const struct fplinux_ui_command *command);
void fplinux_ui_screen_remove_command(struct fplinux_ui_screen *screen, int id);
void fplinux_ui_screen_set_listener(struct fplinux_ui_screen *screen,
				    fplinux_ui_command_cb command,
				    fplinux_ui_change_cb change, void *context);

/*
 * Item commands: a list row's or form item's own
 * commands, offered only while it has focus. The soft keys then choose from
 * the screen's commands and the focused item's, by priority, with an item
 * command first on equal priority; the options menu lists them in that
 * order. An OK command of a row of an IMPLICIT list replaces
 * FPLINUX_UI_SELECT_COMMAND on that row. Labels are copied; adding an id
 * twice to the same row or item replaces it. Commands move with their rows
 * when rows are inserted or deleted; a hidden item offers none. Fails with
 * EINVAL for another kind of screen, an index out of range or a command
 * that fplinux_ui_screen_add_command() would refuse.
 */
bool fplinux_ui_list_add_item_command(struct fplinux_ui_screen *list,
				      size_t index,
				      const struct fplinux_ui_command *command);
bool fplinux_ui_form_add_item_command(struct fplinux_ui_screen *form,
				      size_t item,
				      const struct fplinux_ui_command *command);
/* The same command with an LF registration generation; 0 is unversioned. */
bool fplinux_ui_form_add_item_command_version(
	struct fplinux_ui_screen *form, size_t item,
	const struct fplinux_ui_command *command, int version);
void fplinux_ui_screen_remove_item_command(struct fplinux_ui_screen *screen,
					   size_t index, int id);
typedef void (*fplinux_ui_item_command_cb)(struct fplinux_ui *ui,
					   struct fplinux_ui_screen *screen,
					   size_t index, int command_id,
					   void *context);
/*
 * Without an item listener, item commands reach the screen's command
 * listener; fplinux_ui_screen_get_command_item() then names the item.
 */
void fplinux_ui_screen_set_item_listener(struct fplinux_ui_screen *screen,
					 fplinux_ui_item_command_cb listener,
					 void *context);
/* During a command callback: the item whose command fired, else SIZE_MAX. */
size_t
fplinux_ui_screen_get_command_item(const struct fplinux_ui_screen *screen);
/* During a command callback: the fired item command's registration, else 0. */
int fplinux_ui_screen_get_command_version(
	const struct fplinux_ui_screen *screen);
bool fplinux_ui_screen_set_title(struct fplinux_ui_screen *screen,
				 const char *title);
/*
 * One right-aligned status in the existing title band. Strings are copied;
 * NULL or empty full clears it, and NULL compact uses full. Full is shown
 * when it fits beside the whole title and the normal spacing; otherwise
 * compact is shown and only the title may end with dots. The caller supplies
 * a compact status that fits the band. Neither text scrolls while a status
 * is set. A status does not create a band without a title. False with EINVAL
 * for an alert or NULL screen; an allocation failure keeps the old status.
 */
bool fplinux_ui_screen_set_header_status(struct fplinux_ui_screen *screen,
					 const char *full, const char *compact);
/* The screen's data pointer for the application. */
void fplinux_ui_screen_set_data(struct fplinux_ui_screen *screen, void *data);
void *fplinux_ui_screen_get_data(const struct fplinux_ui_screen *screen);
/*
 * The size of the screen's content area for the current fplinux_ui_width()
 * and fplinux_ui_height(): below its title band, or all of it without a
 * title, such as a Canvas's drawing area. For an alert, the inside of its
 * box at the largest size the box may take. False with EINVAL for a NULL
 * argument.
 */
bool fplinux_ui_screen_get_content_size(const struct fplinux_ui_screen *screen,
					int *width, int *height);

/*
 * Application navigation. The runtime already owns a constructed screen;
 * these calls change its place, not its ownership. Success cancels a runtime
 * choice above the stack. Failure preserves both the stack and that choice:
 * EINVAL for a NULL argument, ENOENT for a screen outside this runtime, EBUSY
 * for a screen already shown or while a row provider/navigation is running.
 * A refused screen remains available for a later navigation or final close.
 */
bool fplinux_ui_push(struct fplinux_ui *ui, struct fplinux_ui_screen *screen);
/*
 * Opens a child. During a high-level Options command callback, Back from
 * this child also restores that owner's Options, with the selected command
 * and scroll position. Other calls act like push. The command's type does
 * not establish navigation: SCREEN and HELP still describe its key scope.
 */
bool fplinux_ui_navigate(struct fplinux_ui *ui,
			 struct fplinux_ui_screen *screen);
bool fplinux_ui_replace(struct fplinux_ui *ui,
			struct fplinux_ui_screen *screen);
/* False with ENOENT for the only screen; EBUSY during a row provider/navigation. */
bool fplinux_ui_pop(struct fplinux_ui *ui);
/* Deletes screens above target; ENOENT if target is not in this app stack. */
bool fplinux_ui_pop_to(struct fplinux_ui *ui, struct fplinux_ui_screen *target);
/* The application's top screen, excluding runtime Form/Open with choices. */
struct fplinux_ui_screen *fplinux_ui_current(const struct fplinux_ui *ui);
/*
 * Removes one stacked screen and deletes it, preserving every screen above
 * and below it. Unlike fplinux_ui_pop_to(), it never deletes an unrelated
 * screen above the target and does not close a foreign menu or transient.
 * False with EINVAL for NULL, ENOENT when the screen is not stacked in this
 * application, EBUSY for the active transient or an active navigation.
 */
bool fplinux_ui_remove(struct fplinux_ui *ui, struct fplinux_ui_screen *screen);
/*
 * Requests one callback after this screen's next committed frame and the
 * following Wayland sync. The screen must be current when that frame is
 * submitted; a foreign screen above it delays the request. A later request
 * for the same UI replaces the earlier one; NULL cancels the matching
 * request. Deleting the screen or closing the UI cancels it. context is
 * borrowed until the callback or cancellation. False with EINVAL for NULL,
 * ENOENT when the screen is not stacked, EBUSY while another screen already
 * owns the pending request.
 */
typedef void (*fplinux_ui_screen_commit_cb)(struct fplinux_ui *ui,
					    struct fplinux_ui_screen *screen,
					    void *context);
bool fplinux_ui_screen_after_commit(struct fplinux_ui *ui,
				    struct fplinux_ui_screen *screen,
				    fplinux_ui_screen_commit_cb callback,
				    void *context);
/*
 * Returns to the immediate parent, restoring its current Options after a
 * navigate from that menu. Removed commands are not restored. Leaves the
 * application from its first screen.
 */
void fplinux_ui_go_back(struct fplinux_ui *ui);

/*
 * List. IMPLICIT reports OK on a row as FPLINUX_UI_SELECT_COMMAND; EXCLUSIVE
 * marks exactly one row (radio) and MULTIPLE toggles rows (check), both
 * reporting the change through the change callback. EXCLUSIVE reports OK
 * also on the row already marked, so that OK can mean "choose and return";
 * unmarking a row of an EXCLUSIVE list is ignored.
 */
enum fplinux_ui_list_kind {
	FPLINUX_UI_LIST_IMPLICIT,
	FPLINUX_UI_LIST_EXCLUSIVE,
	FPLINUX_UI_LIST_MULTIPLE,
};

struct fplinux_ui_screen *fplinux_ui_list_new(struct fplinux_ui *ui,
					      const char *title,
					      enum fplinux_ui_list_kind kind);
/*
 * detail, which may be NULL, is shown on a second line under the text; the
 * first detail gives every row of the list the taller detail pitch. A list
 * configured with fplinux_ui_list_set_value_details() may use a right column.
 */
size_t fplinux_ui_list_append(struct fplinux_ui_screen *list, const char *text,
			      const char *detail);
/*
 * Inserts a row before index (index == size appends). Returns its index, or
 * SIZE_MAX with errno EINVAL for index > size. Rows after it, their marks,
 * icons and item commands move down by one; the focused row stays the
 * same row, at the same place on the screen when it can. A first row takes
 * the focus. Programmatic changes never call the change listener.
 */
size_t fplinux_ui_list_insert(struct fplinux_ui_screen *list, size_t index,
			      const char *text, const char *detail);
/*
 * Deletes the row at index; false with EINVAL when out of range. A deleted
 * focus goes to the row that takes its index, or to the new last row; when
 * an EXCLUSIVE list loses its marked row, the row that receives the focus
 * is marked.
 */
bool fplinux_ui_list_delete(struct fplinux_ui_screen *list, size_t index);
bool fplinux_ui_list_set(struct fplinux_ui_screen *list, size_t index,
			 const char *text, const char *detail);
void fplinux_ui_list_delete_all(struct fplinux_ui_screen *list);
size_t fplinux_ui_list_size(const struct fplinux_ui_screen *list);
/*
 * Up and Down move the focus by a row and wrap at the ends. Left and Right
 * move by a visible page and stop at the ends. An empty list has no focus:
 * SIZE_MAX.
 */
size_t fplinux_ui_list_get_focused(const struct fplinux_ui_screen *list);
/*
 * The first completely visible row; SIZE_MAX for an empty list or another
 * screen. If no whole row fits, returns the first intersecting row.
 */
size_t fplinux_ui_list_get_first_visible(const struct fplinux_ui_screen *list);
/*
 * Scrolls row index to the top of the view as far as the list scrolls: the
 * last page stops at the end of the list, an index past the end shows that
 * page, and the focused row stays wholly visible. To restore a view, set the
 * focus first, then the first visible row. Nothing changes for an empty list
 * or another screen, and a list already showing that row is not redrawn.
 */
void fplinux_ui_list_set_first_visible(struct fplinux_ui_screen *list,
				       size_t index);
void fplinux_ui_list_set_focused(struct fplinux_ui_screen *list, size_t index);
/*
 * Reports a focus move made with the navigation keys, separately from the
 * change listener for marked values. Programmatic focus and row edits stay
 * quiet. NULL removes the listener; the callback may delete the list.
 */
void fplinux_ui_list_set_focus_listener(struct fplinux_ui_screen *list,
					fplinux_ui_change_cb focused,
					void *context);
bool fplinux_ui_list_is_selected(const struct fplinux_ui_screen *list,
				 size_t index);
void fplinux_ui_list_set_selected(struct fplinux_ui_screen *list, size_t index,
				  bool selected);
/* The centre legend for IMPLICIT/EXCLUSIVE lists; NULL restores "Select". */
bool fplinux_ui_list_set_select_label(struct fplinux_ui_screen *list,
				      const char *label);
/*
 * Current values: a right-aligned inline column in landscape, a second line
 * otherwise. Longer values use the normal focused-row marquee. Call before
 * adding rows: EBUSY for a populated list, EINVAL for another screen or a
 * virtual list. Ordinary descriptive details keep their second line.
 */
bool fplinux_ui_list_set_value_details(struct fplinux_ui_screen *list);

/*
 * Images take an LVGL image source: the path of a PNG file, or a pointer to
 * an lv_image_dsc_t in any format LVGL draws, including PNG data. The runtime
 * decodes the image once when it is set, scaled down with its proportions
 * kept and never scaled up, and keeps its own copy: the file and the
 * descriptor are not used afterwards. A file may hold up to 1 MiB and an
 * image up to one million pixels. Failures set errno: the file's own error,
 * EINVAL for an image that cannot be decoded, EFBIG above the limits.
 */

enum fplinux_ui_list_icon_kind {
	FPLINUX_UI_LIST_ICON_IMAGE,
	FPLINUX_UI_LIST_ICON_APP_TILE,
};

/*
 * Shows src at the left of the row in a square box of the profile's
 * row_icon_size; NULL removes the icon. An alpha-only image (a system glyph
 * or a "-symbolic.png" file) is drawn in the row's text colour. APP_TILE
 * adds the theme's tile ring around a colour image while its row is focused.
 * Once a row has an icon, the rows without one keep an empty box.
 * An unknown kind fails with EINVAL.
 */
bool fplinux_ui_list_set_icon(struct fplinux_ui_screen *list, size_t index,
			      const void *src,
			      enum fplinux_ui_list_icon_kind kind);
/* Stored rows: use the title font for the primary text; EINVAL for other rows. */
bool fplinux_ui_list_set_emphasis(struct fplinux_ui_screen *list, size_t index,
				  bool emphasis);
/*
 * Stored rows: an optional trailing status image, drawn in the text colour.
 * Borrows src until replaced or the row is deleted; NULL removes it. A
 * runtime-owned glyph stays valid until close. EINVAL for another row/list.
 */
bool fplinux_ui_list_set_trailing_icon(struct fplinux_ui_screen *list,
				       size_t index, const void *src);
/*
 * Stored rows share one trailing slot for an icon, value or level bar.
 * A NULL value clears the slot. A level requires minimum < maximum, a span
 * no greater than INT32_MAX and a value in range. It gives all rows the
 * detail pitch and shows its number below the caption, with arrows on the
 * focused row.
 */
bool fplinux_ui_list_set_trailing_value(struct fplinux_ui_screen *list,
					size_t index, const char *value);
bool fplinux_ui_list_set_level(struct fplinux_ui_screen *list, size_t index,
			       int32_t minimum, int32_t maximum, int32_t value);

/*
 * Virtual list, for large data sets: a List whose rows are not stored. The
 * runtime asks the row callback for a row each time it becomes visible or
 * is invalidated, keeping objects only for the visible rows, so memory does
 * not grow with count. It looks like any List, details, icons and markers
 * included. OK on a row of an EXCLUSIVE or MULTIPLE virtual list calls the
 * change listener: the application updates its data and invalidates the
 * row. fplinux_ui_list_append(), _insert(), _delete(), _set(),
 * _is_selected(), _set_selected() and _set_icon() fail with EINVAL on a
 * virtual list; focus and item commands work by index.
 *
 * The runtime supplies a full zeroed struct fplinux_ui_virtual_row before
 * each call. The provider synchronously fills data only; navigation returns
 * EBUSY until it returns. It must not mutate lists, delete objects or close
 * the runtime. The runtime copies the strings
 * and decodes the icon after the callback returns, so they must stay valid
 * until the runtime calls the row callback again or the application's code
 * runs again: point them at the application's data or at a static buffer,
 * never at a local array of the callback.
 */
struct fplinux_ui_virtual_row {
	/* Required. */
	const char *text;
	/* NULL for none; a second line as in every list. */
	const char *detail;
	/* An image source as for fplinux_ui_list_set_icon(), or NULL. */
	const void *icon;
	/* EXCLUSIVE and MULTIPLE lists. */
	bool marked;
	/* IMAGE by default; APP_TILE adds the focused tile ring. */
	enum fplinux_ui_list_icon_kind icon_kind;
	/* Optional small PNG preview. The row uses icon if it is unavailable. */
	const lv_image_dsc_t *preview;
};

/* Fills row for index; returns false to show an empty row. */
typedef bool (*fplinux_ui_virtual_row_cb)(struct fplinux_ui *ui,
					  struct fplinux_ui_screen *list,
					  size_t index,
					  struct fplinux_ui_virtual_row *row,
					  void *context);
struct fplinux_ui_screen *
fplinux_ui_list_new_virtual(struct fplinux_ui *ui, const char *title,
			    enum fplinux_ui_list_kind kind, size_t count,
			    fplinux_ui_virtual_row_cb row, void *context);
/* The data of rows first .. first + count - 1 changed: visible ones are asked again. */
void fplinux_ui_list_invalidate(struct fplinux_ui_screen *list, size_t first,
				size_t count);
/* count rows were inserted before index / deleted from index in the data. */
void fplinux_ui_list_rows_inserted(struct fplinux_ui_screen *list, size_t index,
				   size_t count);
void fplinux_ui_list_rows_deleted(struct fplinux_ui_screen *list, size_t index,
				  size_t count);

/*
 * Form: a vertical sequence of items under the title band. Up and Down move
 * focus between interactive items and scroll through read-only ones. Item
 * indices are assigned in order from 0 by the append functions; to insert,
 * append and then move the item.
 */
enum fplinux_ui_choice_kind {
	FPLINUX_UI_CHOICE_EXCLUSIVE,
	FPLINUX_UI_CHOICE_MULTIPLE,
	/* One line showing the current choice; OK opens the list of choices. */
	FPLINUX_UI_CHOICE_POPUP,
};

enum fplinux_ui_date_mode {
	FPLINUX_UI_DATE,
	FPLINUX_UI_TIME,
	FPLINUX_UI_DATE_TIME,
};

struct fplinux_ui_screen *fplinux_ui_form_new(struct fplinux_ui *ui,
					      const char *title);
/*
 * A read-only label above wrapped text; either may be NULL. A captionless
 * empty plain string takes no space and retains its item index.
 */
size_t fplinux_ui_form_append_string(struct fplinux_ui_screen *form,
				     const char *label, const char *text);
/*
 * A stacked read-only property with the same text and appearance contract
 * as a string. Adjacent visible plain properties share full-width dividers;
 * the last property has none. Change its text with set_string().
 */
size_t fplinux_ui_form_append_property(struct fplinux_ui_screen *form,
				       const char *label, const char *text);
/*
 * A compact label and value: left and right on one line when both fit,
 * otherwise stacked and fully wrapped. NULL strings are empty. Read-only
 * until it has item commands, then OK runs its first command by priority.
 * Commands and focus do not change its geometry; long actions scroll their
 * complete text before Up/Down leave them. set_value() remains for gauges.
 */
size_t fplinux_ui_form_append_value(struct fplinux_ui_screen *form,
				    const char *label, const char *value);
bool fplinux_ui_form_set_value_text(struct fplinux_ui_screen *form, size_t item,
				    const char *value);
/*
 * Form text fields are single-line; a TextBox is the multi-line editor.
 * constraint is a type of fplinux-ui-text.h, optionally with
 * | FPLINUX_UI_TEXT_PASSWORD. A DECIMAL field shows the system language's
 * separator, but fplinux_ui_form_get_text() returns its number with '.', as
 * strtod() reads it, and fplinux_ui_form_set_text() takes '.' or ','.
 */
size_t fplinux_ui_form_append_text_field(
	struct fplinux_ui_screen *form, const char *label, const char *text,
	size_t max_chars, enum fplinux_ui_text_constraint constraint);
size_t fplinux_ui_form_append_choice(struct fplinux_ui_screen *form,
				     const char *label,
				     enum fplinux_ui_choice_kind kind,
				     const char *const *choices, size_t count);
/* An interactive gauge changes with Left and Right; otherwise a progress bar. */
size_t fplinux_ui_form_append_gauge(struct fplinux_ui_screen *form,
				    const char *label, int minimum, int maximum,
				    int value, bool interactive);
/*
 * Shows the value in the system language: DATE as its short date, TIME as
 * the 24-hour clock, DATE_TIME as both after a space. OK edits it as numbers
 * in the order shown, such as month, day, year in English: Left/Right move
 * between parts, Up adds 1 to the focused part and Down subtracts 1, digits
 * type.
 */
size_t fplinux_ui_form_append_date(struct fplinux_ui_screen *form,
				   const char *label,
				   enum fplinux_ui_date_mode mode,
				   time_t value);
/*
 * One HH:MM:SS value, from 00:00:00 through 99:59:59, edited like Date/Time.
 * Values are elapsed seconds, independent of the calendar and timezone.
 * Append returns SIZE_MAX and set returns false with ERANGE above 359999.
 */
size_t fplinux_ui_form_append_duration(struct fplinux_ui_screen *form,
				       const char *label, unsigned int seconds);
/*
 * A read-only image, centred and no wider than the form; label may be NULL.
 * The source is an image source as for fplinux_ui_list_set_icon().
 */
size_t fplinux_ui_form_append_image(struct fplinux_ui_screen *form,
				    const char *label, const void *src);

bool fplinux_ui_form_set_string(struct fplinux_ui_screen *form, size_t item,
				const char *text);
/*
 * Borrows the text until the item changes or the screen is deleted. Repeated
 * reads keep the result valid. Returns NULL for an invalid item, or with
 * ENOMEM if a DECIMAL field's normalized result cannot be prepared.
 */
const char *fplinux_ui_form_get_text(const struct fplinux_ui_screen *form,
				     size_t item);
bool fplinux_ui_form_set_text(struct fplinux_ui_screen *form, size_t item,
			      const char *text);
/* Exclusive and popup choices: the chosen index. */
size_t fplinux_ui_form_get_choice(const struct fplinux_ui_screen *form,
				  size_t item);
void fplinux_ui_form_set_choice(struct fplinux_ui_screen *form, size_t item,
				size_t index);
/* Multiple choices: one flag per choice. */
bool fplinux_ui_form_is_chosen(const struct fplinux_ui_screen *form,
			       size_t item, size_t index);
void fplinux_ui_form_set_chosen(struct fplinux_ui_screen *form, size_t item,
				size_t index, bool chosen);
int fplinux_ui_form_get_value(const struct fplinux_ui_screen *form,
			      size_t item);
void fplinux_ui_form_set_value(struct fplinux_ui_screen *form, size_t item,
			       int value);
time_t fplinux_ui_form_get_date(const struct fplinux_ui_screen *form,
				size_t item);
void fplinux_ui_form_set_date(struct fplinux_ui_screen *form, size_t item,
			      time_t value);
/*
 * Called when the user accepts a Date, Time or Duration editor with Done,
 * including an unchanged value. Cancel does not call it. The callback runs
 * before the ordinary change listener, which still reports only changed
 * values. NULL removes the listener.
 */
void fplinux_ui_form_set_edit_listener(struct fplinux_ui_screen *form,
				       fplinux_ui_change_cb accepted,
				       void *context);
/* A Date, Time or Duration editor is active; false for NULL or another screen. */
bool fplinux_ui_form_is_editing(const struct fplinux_ui_screen *form);
/* UINT_MAX with EINVAL for another item or screen. */
unsigned int fplinux_ui_form_get_duration(const struct fplinux_ui_screen *form,
					  size_t item);
bool fplinux_ui_form_set_duration(struct fplinux_ui_screen *form, size_t item,
				  unsigned int seconds);
void fplinux_ui_form_set_focus(struct fplinux_ui_screen *form, size_t item);
/* The focused item; SIZE_MAX when no item has focus or for another screen. */
size_t fplinux_ui_form_get_focus(const struct fplinux_ui_screen *form);

/*
 * The appearance of a string or image item.
 * PLAIN, the default, is read-only content. A HYPERLINK or BUTTON item is
 * drawn as a link or a button and takes the focus like an interactive item
 * while it has item commands (fplinux_ui_form_add_item_command()): OK runs
 * the first of them by priority and the soft keys offer the others. Fails
 * with EINVAL for another kind of item or screen or an unknown appearance.
 */
enum fplinux_ui_appearance {
	FPLINUX_UI_APPEARANCE_PLAIN,
	FPLINUX_UI_APPEARANCE_HYPERLINK,
	FPLINUX_UI_APPEARANCE_BUTTON,
};

bool fplinux_ui_form_set_appearance(struct fplinux_ui_screen *form, size_t item,
				    enum fplinux_ui_appearance appearance);

/*
 * MIDP-style row flow for a Form, off by default. A form that enables it
 * packs adjacent inline items that fit into the same row; the default
 * one-item-per-row layout of every other form is unchanged.
 *
 * An item is inline only while it is a plain StringItem without a label,
 * commands or a locked width, and it does not start with a newline. A
 * trailing newline breaks the row after it. Items with labels, other kinds,
 * explicit row breaks, alignment changes and the first item of a row start
 * a new row. This policy keeps the existing labels above their content and
 * lets every item keep its own object, index, commands and focus.
 */
bool fplinux_ui_form_set_flow(struct fplinux_ui_screen *form, bool flow);

/*
 * Generic layout directives of one form item; an application translates
 * its own toolkit's values. NEWLINE_BEFORE/AFTER force a row break;
 * INLINE permits sharing a row with adjacent items; EXPAND lets an item
 * take the remaining row width. An alignment other than LEFT starts a new
 * row and positions the item's content.
 */
enum fplinux_ui_item_layout {
	FPLINUX_UI_ITEM_NEWLINE_BEFORE = 1 << 0,
	FPLINUX_UI_ITEM_NEWLINE_AFTER = 1 << 1,
	FPLINUX_UI_ITEM_INLINE = 1 << 2,
	FPLINUX_UI_ITEM_EXPAND = 1 << 3,
	FPLINUX_UI_ITEM_ALIGN_LEFT = 1 << 4,
	FPLINUX_UI_ITEM_ALIGN_CENTER = 1 << 5,
	FPLINUX_UI_ITEM_ALIGN_RIGHT = 1 << 6,
};

bool fplinux_ui_form_set_item_layout(struct fplinux_ui_screen *form,
				     size_t item, unsigned int layout);

/*
 * A size the application locked for one item; -1 leaves a dimension
 * unlocked. In flow mode a locked width places the item on its own row and
 * wraps its text; a locked height fixes the row height. The runtime still
 * clamps both to the form width. Unlocked items keep the size their content
 * and the form policy give them.
 */
bool fplinux_ui_form_set_item_size(struct fplinux_ui_screen *form, size_t item,
				   int width, int height);

/*
 * An application-drawn form row. The application paints its content when
 * paint runs and later supplies the pixels with set_custom_image(); the
 * runtime owns the label, placement, clipping, focus and scrolling. paint
 * runs on the runtime thread, outside the application's own painter; it
 * must only arrange later work, not call back into the VM or mutate the
 * form. tag identifies this generation of the row and is repeated in every
 * callback; a result for another tag is stale.
 *
 * The row takes focus and offers its item commands while it has any. This
 * runtime does not deliver optional key, pointer or internal-traversal
 * events to such a row.
 */
typedef void (*fplinux_ui_form_custom_paint_cb)(struct fplinux_ui *ui,
						struct fplinux_ui_screen *form,
						size_t item, int tag, int width,
						int height, void *context);
typedef void (*fplinux_ui_form_custom_visibility_cb)(
	struct fplinux_ui *ui, struct fplinux_ui_screen *form, size_t item,
	int tag, bool visible, void *context);

/*
 * Appends a custom row. width and height are the requested content size;
 * -1 uses the form width and the minimum height. layout is a combination
 * of FPLINUX_UI_ITEM_* values. paint and visibility may be NULL; the row
 * then keeps its placeholder. Returns the item index, or SIZE_MAX with
 * errno.
 */
size_t
fplinux_ui_form_append_custom(struct fplinux_ui_screen *form, const char *label,
			      int tag, unsigned int layout, int width,
			      int height, fplinux_ui_form_custom_paint_cb paint,
			      fplinux_ui_form_custom_visibility_cb visibility,
			      void *context);

/* Replaces the custom row's pixels; tag must match the row's generation. */
bool fplinux_ui_form_set_custom_image(struct fplinux_ui_screen *form,
				      size_t item, int tag, const void *src);
/* Updates the requested content size; -1 leaves a dimension as it is. */
bool fplinux_ui_form_set_custom_size(struct fplinux_ui_screen *form,
				     size_t item, int tag, int width,
				     int height);
/*
 * An application-locked total Item size: label, border and padding are
 * included, as MIDP setPreferredSize() defines. The runtime derives and
 * reports the actual content rectangle.
 */
bool fplinux_ui_form_set_custom_locked_size(struct fplinux_ui_screen *form,
					    size_t item, int tag,
					    int total_width, int total_height);
/* The actual visibility of the row, after clipping and scrolling. */
bool fplinux_ui_form_custom_is_visible(const struct fplinux_ui_screen *form,
				       size_t item, int tag);
/* The application finished (or abandoned) a paint request. */
bool fplinux_ui_form_custom_paint_done(struct fplinux_ui_screen *form,
				       size_t item, int tag, bool painted);
/* A terminal paint error: keep the row dirty, do not retry immediately. */
bool fplinux_ui_form_custom_paint_failed(struct fplinux_ui_screen *form,
					 size_t item, int tag);
/*
 * The pending paint request's state: 0 none, 1 active, 2 cancelled by a
 * hide but not yet acknowledged by the VM.
 */
bool fplinux_ui_form_custom_paint_state(const struct fplinux_ui_screen *form,
					size_t item, int tag, int *state);
/* The row's horizontal margin, frame border and label gap in its profile. */
bool fplinux_ui_form_item_insets(const struct fplinux_ui_screen *form,
				 int *margin, int *border, int *gap);
/* The stored item's identity within its form; 0 when out of range. */
int fplinux_ui_form_item_identity(const struct fplinux_ui_screen *form,
				  size_t item);
/*
 * Total preferred size of a stored item, measured by the runtime with its
 * own font, shaping and label metrics; -1 width means unwrapped.
 */
bool fplinux_ui_form_get_item_preferred_size(
	const struct fplinux_ui_screen *form, size_t item, int max_width,
	int *width, int *height);
/* The native label size of the custom row with this tag, at max_width. */
bool fplinux_ui_form_get_custom_label_size(const struct fplinux_ui_screen *form,
					   size_t item, int tag, int max_width,
					   int *width, int *height);
/*
 * Asks for a paint when the row is visible. Requests coalesce; one that
 * arrives while a paint is pending makes the next paint necessary too.
 */
bool fplinux_ui_form_invalidate_custom(struct fplinux_ui_screen *form,
				       size_t item, int tag);
/* The content area currently granted, for a paint request. */
bool fplinux_ui_form_get_custom_content_size(
	const struct fplinux_ui_screen *form, size_t item, int tag, int *width,
	int *height);

/*
 * The item at from moves to index to and the items between shift by one;
 * their indices, focus and item commands follow. False with EINVAL out of
 * range.
 */
bool fplinux_ui_form_move_item(struct fplinux_ui_screen *form, size_t from,
			       size_t to);
/*
 * Deletes an item; the items after it shift down by one. A deleted focused
 * item passes the focus to the next item that can take it, else to the
 * previous one. False with EINVAL out of range.
 */
bool fplinux_ui_form_delete(struct fplinux_ui_screen *form, size_t item);
/* Leaves an empty form with no focus. */
void fplinux_ui_form_delete_all(struct fplinux_ui_screen *form);
/*
 * A hidden item keeps its index, takes no space and never has focus; a
 * focused item that is hidden passes the focus on as a deleted one does.
 */
bool fplinux_ui_form_set_hidden(struct fplinux_ui_screen *form, size_t item,
				bool hidden);
bool fplinux_ui_form_is_hidden(const struct fplinux_ui_screen *form,
			       size_t item);
/*
 * Changes a text field's constraint, as fplinux_ui_text_set_constraint()
 * does; FPLINUX_UI_TEXT_UNEDITABLE makes it read-only. False with EINVAL
 * for an item that is not a text field or a constraint it refuses.
 */
bool fplinux_ui_form_set_constraint(struct fplinux_ui_screen *form, size_t item,
				    enum fplinux_ui_text_constraint constraint);

/*
 * TextBox: a full-screen multi-line text field. While it holds text the
 * right soft key is Clear; when it is empty, the screen's BACK command.
 */
struct fplinux_ui_screen *fplinux_ui_text_box_new(struct fplinux_ui *ui,
						  const char *title,
						  const char *text,
						  size_t max_chars);
const char *fplinux_ui_text_box_get(const struct fplinux_ui_screen *box);
bool fplinux_ui_text_box_set(struct fplinux_ui_screen *box, const char *text);
/*
 * Cancels symbol selection without replacing the field.
 * False with EINVAL for a screen that is not a TextBox.
 */
bool fplinux_ui_text_box_cancel_picker(struct fplinux_ui_screen *box);
/*
 * As fplinux_ui_form_set_constraint() for the box's field. A read-only box
 * scrolls its text by a line with Up and Down and by a page with Left and
 * Right, and its right soft key keeps the screen's back command.
 */
bool fplinux_ui_text_box_set_constraint(
	struct fplinux_ui_screen *box,
	enum fplinux_ui_text_constraint constraint);

/*
 * Alert: a message box over the current screen. A timed alert closes itself
 * after timeout_ms without calling the listener; with timeout 0 it stays
 * until a command. Without commands it offers "Close" unless it is busy (see
 * fplinux_ui_alert_set_progress()). A confirmation has the application's
 * commands and starts with the cancelling one on the right soft key. A
 * command removes the alert before its listener runs, so the listener must
 * not pop it; the alert stays readable during the call and is deleted after
 * it. When the alert closed by its timeout, Close or a command was the only
 * screen, the application then leaves as fplinux_ui_go_back() does from its
 * first screen, unless the listener pushed or replaced a screen. A commandless
 * informational alert opened by navigate restores its owner's Options after
 * Close or timeout, provided that owner is still current.
 */
enum fplinux_ui_alert_kind {
	FPLINUX_UI_ALERT_INFO,
	FPLINUX_UI_ALERT_CONFIRMATION,
	FPLINUX_UI_ALERT_WARNING,
	FPLINUX_UI_ALERT_ERROR,
};

/* The semantic frame colour for native and custom alert boxes. */
lv_color_t fplinux_ui_alert_color(const struct fplinux_ui *ui,
				  enum fplinux_ui_alert_kind kind);

struct fplinux_ui_screen *fplinux_ui_alert_new(struct fplinux_ui *ui,
					       enum fplinux_ui_alert_kind kind,
					       const char *title,
					       const char *text,
					       unsigned int timeout_ms);
/*
 * Makes the alert a busy indicator below its text: a spinner when maximum is
 * 0, for work of unknown length, or a progress bar at value out of maximum,
 * clamped, which later calls update. The spinner turns only while the alert
 * is on top and the application is visible. A busy alert ignores its timeout
 * and, without commands, offers no Close: the application removes it with
 * fplinux_ui_pop() while it is on top of another screen, or replaces it when
 * it is the only one. A CANCEL command on the right soft key lets the user
 * stop the work; like every alert command it removes the alert before the
 * listener runs, which then must neither pop nor update it and must forget
 * it: the runtime deletes it after the call.
 * Fails with EINVAL for another screen or a negative maximum.
 */
bool fplinux_ui_alert_set_progress(struct fplinux_ui_screen *alert, int value,
				   int maximum);
/*
 * Replaces the alert's message, also while it is shown; NULL or "" leaves
 * it without one. The box takes the size of the new text as it does when
 * the alert is created. Fails with EINVAL for another screen.
 */
bool fplinux_ui_alert_set_text(struct fplinux_ui_screen *alert,
			       const char *text);
/*
 * A fixed caption below the progress indicator. Updating it preserves the
 * message's scroll position; NULL or "" removes it. EINVAL for another screen.
 */
bool fplinux_ui_alert_set_footer(struct fplinux_ui_screen *alert,
				 const char *text);

/*
 * Waiting for work that keeps the current screen, such as reading a folder.
 *
 * fplinux_ui_wait_begin() shows nothing at first: the application's top
 * screen, the origin, keeps its content but takes no input. It shows the
 * legends it had when the wait began, also when the application changes its
 * commands meanwhile.
 * Back, the right soft key, calls cancel once; without cancel, Back is
 * ignored like every other key. Like navigation, beginning closes an open
 * options menu or runtime choice. Screens that the application pushes above
 * the origin while it waits, such as a question, work as usual.
 *
 * Work that lasts longer than half a second gets a busy alert over the
 * origin with title and text above a spinner; a screen above the origin
 * holds the alert back until the origin is on top again. Once shown, the
 * alert stays at least half a second, so that it never flashes. It offers
 * Cancel until cancel has been called; a Cancel after fplinux_ui_wait_end()
 * does nothing, so that the legends change only when the alert goes. Until
 * fplinux_ui_wait_end(), the application may change the alert's title,
 * text, footer and progress and give it a key filter, for example for a
 * system key; it must not add commands to it, navigate to it
 * or use it afterwards.
 *
 * fplinux_ui_wait_end() finishes from the runtime's loop, after the call
 * returns, once a shown alert has had its time and no application screen is
 * above the origin or the alert: the alert goes and done runs with the
 * origin as the current screen. done presents the result with ordinary
 * navigation, such as pushing the next screen, replacing the origin or
 * pushing an error alert, in the same frame; NULL leaves the origin as it
 * is. Input reaches the origin again before done runs.
 *
 * One wait runs at a time. Navigation that removes the origin or the alert
 * ends the wait without calling cancel or done. Each callback receives the
 * context given with it.
 */
typedef void (*fplinux_ui_wait_cb)(struct fplinux_ui *ui, void *context);

/*
 * Returns the busy alert, or NULL with errno: EINVAL for a NULL ui, ENOENT
 * without a screen, EBUSY during another wait or while a row provider or
 * navigation runs, or the error of creating the alert.
 */
struct fplinux_ui_screen *fplinux_ui_wait_begin(struct fplinux_ui *ui,
						const char *title,
						const char *text,
						fplinux_ui_wait_cb cancel,
						void *context);
/* False with EINVAL for a NULL ui, ENOENT when no wait is left to end. */
bool fplinux_ui_wait_end(struct fplinux_ui *ui, fplinux_ui_wait_cb done,
			 void *context);

/*
 * Canvas: a screen the application draws itself with LVGL below the title
 * band (no band when title is NULL). Commands still go to the soft keys;
 * every other key goes to the key handler.
 * The drawing area is fplinux_ui_width() x (fplinux_ui_height() -
 * fplinux_ui_metrics(ui)->header_height) with a title, the whole surface
 * without one.
 */
typedef void (*fplinux_ui_canvas_key_cb)(struct fplinux_ui *ui,
					 struct fplinux_ui_screen *canvas,
					 const struct fplinux_ui_key *key,
					 void *context);

struct fplinux_ui_screen *fplinux_ui_canvas_new(struct fplinux_ui *ui,
						const char *title);
lv_obj_t *fplinux_ui_canvas_object(struct fplinux_ui_screen *canvas);
/* Show the standard command bar and reserve its height in full screen. */
void fplinux_ui_canvas_set_fullscreen_bar(struct fplinux_ui_screen *canvas,
					  bool enabled);
void fplinux_ui_canvas_set_key_handler(struct fplinux_ui_screen *canvas,
				       fplinux_ui_canvas_key_cb handler,
				       void *context);
/*
 * Reports actual focus changes after updating the Canvas state: visibility,
 * screen navigation and menus activate or suspend it. Register before push
 * for the initial activation. Registration and final close do not call it.
 * The callback may adjust its own timers and child objects; it must not
 * navigate, delete the Canvas or close the runtime.
 */
typedef void (*fplinux_ui_canvas_active_cb)(struct fplinux_ui *ui,
					    struct fplinux_ui_screen *canvas,
					    bool active, void *context);
void fplinux_ui_canvas_set_active_listener(struct fplinux_ui_screen *canvas,
					   fplinux_ui_canvas_active_cb callback,
					   void *context);
/*
 * The filter runs before screen commands and ordinary element key routing.
 * Returning true owns the key, including its release; false leaves it to
 * ordinary routing. This lets an input component handle a held soft key.
 */
typedef bool (*fplinux_ui_screen_key_filter_cb)(
	struct fplinux_ui *ui, struct fplinux_ui_screen *screen,
	const struct fplinux_ui_key *key, void *context);
void fplinux_ui_screen_set_key_filter(struct fplinux_ui_screen *screen,
				      fplinux_ui_screen_key_filter_cb filter,
				      void *context);
enum fplinux_ui_canvas_repeat {
	FPLINUX_UI_CANVAS_REPEAT_NONE,
	FPLINUX_UI_CANVAS_REPEAT_NAVIGATION,
};

/*
 * NONE is the default. NAVIGATION repeats arrows. Covering or leaving the
 * Canvas, or changing its repeat policy, cancels the hold.
 */
void fplinux_ui_canvas_set_key_repeat(struct fplinux_ui_screen *canvas,
				      enum fplinux_ui_canvas_repeat policy);

#endif
