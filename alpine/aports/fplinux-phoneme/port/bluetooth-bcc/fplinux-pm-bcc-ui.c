/* SPDX-License-Identifier: GPL-2.0-only */
/* fplinux-check: package-embedded */
/*
 * The phoneME shell is the BCC user interface for a server connection that
 * asked for authorization. The dialog is a normal shell alert, not a MIDlet
 * Displayable: a MIDlet cannot replace or pop it through Display.setCurrent().
 */
#include "fplinux-pm-bcc-ui.h"

#include "fplinux-pm-bcc.h"
#include "../lf-screens/fplinux-pm-lf-bcc.h"

#include <fplinux/fplinux-ui-screen.h>
#include <fplinux/fplinux-ui.h>
#include <errno.h>
#include <libintl.h>
#include <stdint.h>
#include <stdio.h>

#define _(text) gettext(text)

enum bcc_command {
	BCC_ALLOW = 1,
	BCC_REJECT,
};

/*
 * One dialog owner. The callback checks this screen and token, not a global
 * id: a command delivered to an older alert or a newer alert that has not
 * been committed yet cannot approve the current request. Until the runtime
 * confirms this screen's committed frame and following Wayland sync, the key
 * filter consumes every press, so a second keydown from the same batch cannot
 * dismiss the new dialog.
 */
struct bcc_binding {
	struct fplinux_ui_screen *screen;
	int id;
	unsigned int token;
	bool armed;
};

#define BCC_BINDINGS 4

static struct fplinux_ui *bcc_ui;
static bool bcc_visible;
static void (*bcc_wake)(void *);
static void *bcc_wake_context;
static struct bcc_binding bcc_bindings[BCC_BINDINGS];
static struct bcc_binding *bcc_current;
static unsigned int bcc_epoch;
static unsigned int bcc_next_slot;

static void wake(void)
{
	if (bcc_wake)
		bcc_wake(bcc_wake_context);
}

static void bcc_core_wake(void *context)
{
	(void)context;
	wake();
}

static void bcc_invalidate(void)
{
	bcc_current = NULL;
	++bcc_epoch;
}

static struct bcc_binding *bcc_new_binding(struct fplinux_ui_screen *screen,
					   int id)
{
	struct bcc_binding *binding =
		&bcc_bindings[bcc_next_slot++ % BCC_BINDINGS];

	binding->screen = screen;
	binding->id = id;
	binding->armed = false;
	binding->token = ++bcc_epoch;
	bcc_current = binding;
	return binding;
}

static bool bcc_remove_dialog(void)
{
	struct fplinux_ui_screen *screen;

	if (!bcc_current)
		return true;
	screen = bcc_current->screen;
	if (bcc_ui)
		(void)fplinux_ui_screen_after_commit(bcc_ui, screen, NULL,
						     NULL);
	if (!bcc_ui || !screen || !fplinux_ui_remove(bcc_ui, screen))
		return false;
	bcc_invalidate();
	return true;
}

static void bcc_dialog_committed(struct fplinux_ui *ui,
				 struct fplinux_ui_screen *screen,
				 void *context)
{
	struct bcc_binding *binding = context;

	(void)ui;
	if (binding == bcc_current && binding->screen == screen &&
	    binding->token == bcc_epoch)
		binding->armed = true;
}

static bool bcc_dialog_key_filter(struct fplinux_ui *ui,
				  struct fplinux_ui_screen *screen,
				  const struct fplinux_ui_key *key,
				  void *context)
{
	struct bcc_binding *binding = context;

	(void)ui;
	(void)key;
	if (!binding || binding != bcc_current || screen != binding->screen ||
	    binding->token != bcc_epoch)
		return false;
	/* A key from the presentation batch cannot reach an undrawn dialog. */
	return !binding->armed;
}

static void bcc_dismiss(void *context, int id)
{
	bool removed = false;

	(void)context;
	if (bcc_current && bcc_current->id == id)
		removed = bcc_remove_dialog();
	wake();
	if (removed && bcc_visible)
		fplinux_pm_lf_bcc_modal_ended();
}

static void bcc_command(struct fplinux_ui *ui, struct fplinux_ui_screen *screen,
			int command_id, void *context)
{
	struct bcc_binding *binding = context;
	int id;
	bool allow = command_id == BCC_ALLOW;

	(void)ui;
	if (!binding || binding != bcc_current || binding->token != bcc_epoch ||
	    screen != binding->screen || !binding->armed || binding->id <= 0)
		return;
	id = binding->id;
	if (bcc_ui)
		(void)fplinux_ui_screen_after_commit(bcc_ui, screen, NULL,
						     NULL);
	bcc_invalidate();
	fplinux_pm_bcc_resolve(id, allow);
	fplinux_pm_lf_bcc_modal_ended();
	fplinux_pm_bcc_present_next();
	wake();
}

static bool bcc_present(void *context,
			const struct fplinux_pm_bcc_request *request)
{
	const struct fplinux_ui_command allow = {
		.id = BCC_ALLOW,
		.type = FPLINUX_UI_COMMAND_OK,
		.label = _("Allow"),
	};
	const struct fplinux_ui_command reject = {
		.id = BCC_REJECT,
		.type = FPLINUX_UI_COMMAND_CANCEL,
		.label = _("Reject"),
	};
	struct fplinux_ui_screen *alert;
	struct bcc_binding *binding;
	const char *name;
	char text[320];

	(void)context;
	if (!bcc_ui || !bcc_visible || !request)
		return false;
	if (!bcc_remove_dialog())
		return false;
	if (!fplinux_ui_is_visible(bcc_ui) ||
	    fplinux_ui_lifecycle(bcc_ui) != FPLINUX_UI_FOREGROUND)
		return false;
	if (fplinux_pm_lf_display_transition()) {
		/* The request stays pending and is retried after the transition. */
		errno = EAGAIN;
		return false;
	}
	name = request->service_name && request->service_name[0] ?
		       request->service_name :
		       _("Bluetooth service");
	snprintf(text, sizeof(text),
		 _("Allow “%s” from %s to use this service?"), name,
		 request->peer_address && request->peer_address[0] ?
			 request->peer_address :
			 _("an unknown device"));
	alert = fplinux_ui_alert_new(bcc_ui, FPLINUX_UI_ALERT_CONFIRMATION,
				     _("Bluetooth authorization"), text, 0);
	if (!alert)
		return false;
	if (!fplinux_ui_screen_add_command(alert, &allow) ||
	    !fplinux_ui_screen_add_command(alert, &reject)) {
		return false;
	}
	binding = bcc_new_binding(alert, request->id);
	fplinux_ui_screen_set_listener(alert, bcc_command, NULL, binding);
	fplinux_ui_screen_set_key_filter(alert, bcc_dialog_key_filter, binding);
	if (!fplinux_ui_push(bcc_ui, alert)) {
		bcc_invalidate();
		return false;
	}
	if (!fplinux_ui_screen_after_commit(bcc_ui, alert, bcc_dialog_committed,
					    binding)) {
		fplinux_ui_remove(bcc_ui, alert);
		bcc_invalidate();
		return false;
	}
	return true;
}

void fplinux_pm_bcc_ui_open(struct fplinux_ui *ui)
{
	bcc_ui = ui;
	bcc_invalidate();
	bcc_visible = false;
	fplinux_pm_bcc_set_present(bcc_present, NULL);
	fplinux_pm_bcc_set_dismiss(bcc_dismiss, NULL);
	fplinux_pm_bcc_set_wake(bcc_core_wake, NULL);
}

void fplinux_pm_bcc_ui_close(void)
{
	bcc_visible = false;
	fplinux_pm_bcc_cancel_all();
	fplinux_pm_bcc_set_present(NULL, NULL);
	fplinux_pm_bcc_set_dismiss(NULL, NULL);
	fplinux_pm_bcc_set_wake(NULL, NULL);
	bcc_remove_dialog();
	bcc_invalidate();
	bcc_ui = NULL;
}

void fplinux_pm_bcc_ui_cancel(void)
{
	fplinux_pm_bcc_cancel_all();
	bcc_remove_dialog();
	wake();
}

void fplinux_pm_bcc_ui_set_wake(void (*wake_fn)(void *), void *context)
{
	bcc_wake = wake_fn;
	bcc_wake_context = context;
}

void fplinux_pm_bcc_ui_set_visible(bool visible)
{
	if (!visible) {
		bcc_visible = false;
		fplinux_pm_bcc_ui_cancel();
		return;
	}
	bcc_visible = true;
	fplinux_pm_lf_bcc_modal_ended();
}

bool fplinux_pm_bcc_ui_modal(void)
{
	return bcc_current != NULL;
}
