/* SPDX-License-Identifier: GPL-2.0-only */
#include "fplinux-pm-app.h"
#include "fplinux-pm-vm.h"
#include "fplinux-pm-bluetooth-notice.h"
#include "fplinux-pm-lf-bcc.h"
#include <fplinux/fplinux-ui-screen.h>
#include <fplinux/fplinux-volumes.h>

#include <assert.h>

static enum fplinux_pm_vm_state state;
static bool loaded;

/* The controlled VM has no Bluetooth runtime or LCDUI transitions. */
void fplinux_pm_bluetooth_set_notice(fplinux_pm_bluetooth_notice_fn notice,
				     void *context)
{
	(void)notice;
	(void)context;
}

void fplinux_pm_lf_bcc_modal_ended(void)
{
}

bool fplinux_pm_lf_display_transition(void)
{
	return false;
}

/* Only Java execution is controlled; the shell and its UI runtime stay real. */
bool fplinux_pm_vm_start(const struct fplinux_pm_vm_config *config)
{
	assert(state == FPLINUX_PM_VM_IDLE && config->wakeup &&
	       config->storage_dir);
	state = FPLINUX_PM_VM_RUNNING;
	return true;
}

int fplinux_pm_vm_slice(void)
{
	if (state == FPLINUX_PM_VM_DESTROYING) {
		state = FPLINUX_PM_VM_EXITED;
		return FPLINUX_PM_VM_SLICE_EXITED;
	}
	if (!loaded) {
		struct fplinux_ui *ui = fplinux_pm_app_ui();
		struct fplinux_ui_screen *screen =
			fplinux_ui_form_new(ui, "Example MIDlet");

		assert(screen && fplinux_ui_replace(ui, screen));
		loaded = true;
		fplinux_pm_app_loaded();
	}
	return FPLINUX_PM_VM_SLICE_IDLE;
}

void fplinux_pm_vm_request_destroy(void)
{
	state = FPLINUX_PM_VM_DESTROYING;
}

void fplinux_pm_vm_set_visible(bool visible)
{
	(void)visible;
}

void fplinux_pm_device_visibility(bool visible)
{
	(void)visible;
}

void fplinux_pm_device_session(const struct fplinux_ui_session_message *reply)
{
	(void)reply;
}

void fplinux_pm_files_volumes(const struct fplinux_volume_snapshot *snapshot)
{
	(void)snapshot;
}

bool fplinux_pm_files_take_refresh_request(void)
{
	return false;
}

enum fplinux_pm_vm_state fplinux_pm_vm_get_state(void)
{
	return state;
}

int fplinux_pm_vm_exit_code(void)
{
	return 0;
}

void fplinux_pm_keys_cancel(void)
{
}

void fplinux_pm_canvas_view_changed(void)
{
}
