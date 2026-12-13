/* SPDX-License-Identifier: GPL-2.0-only */
/* fplinux-check: package-embedded */
#include "fplinux-pm-bcc.h"
#include "fplinux-pm-bcc-vm.h"
#include "../lf-screens/fplinux-pm-lf-bcc.h"

#include <jvmspi.h>
#include <kni.h>
#include <midpServices.h>
#include <midp_thread.h>
#include <pcsl_string.h>
#include <sni.h>

#include <stdbool.h>
#include <stddef.h>

static bool string_param(jobject string, char *out, size_t capacity)
{
	jchar chars[FPLINUX_PM_BCC_NAME_BYTES];
	jsize units;
	jsize bytes;

	if (!out || capacity == 0)
		return false;
	if (KNI_IsNullHandle(string)) {
		out[0] = '\0';
		return true;
	}
	units = KNI_GetStringLength(string);
	if (units < 0 || units >= (jsize)(sizeof(chars) / sizeof(chars[0])))
		return false;
	KNI_GetStringRegion(string, 0, units, chars);
	if (pcsl_utf16_convert_to_utf8(chars, units, (jbyte *)out, capacity - 1,
				       &bytes) != PCSL_STRING_OK ||
	    bytes < 0 || (size_t)bytes >= capacity)
		return false;
	out[bytes] = '\0';
	return true;
}

static int java_result(int state)
{
	switch (state) {
	case FPLINUX_PM_BCC_ALLOW:
		return 1;
	case FPLINUX_PM_BCC_DENY:
		return 0;
	case FPLINUX_PM_BCC_CANCELLED:
		return -1;
	default:
		return -2;
	}
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_BccAuthority_request(void)
{
	int token = KNI_GetParameterAsInt(1);
	int transport = KNI_GetParameterAsInt(2);
	int channel = KNI_GetParameterAsInt(3);
	char uuid[FPLINUX_PM_BCC_UUID_BYTES];
	char name[FPLINUX_PM_BCC_NAME_BYTES];
	char peer[FPLINUX_PM_BCC_PEER_BYTES];
	char local[FPLINUX_PM_BCC_PEER_BYTES];
	bool valid;
	int state;

	KNI_StartHandles(4);
	KNI_DeclareHandle(uuid_string);
	KNI_DeclareHandle(name_string);
	KNI_DeclareHandle(peer_string);
	KNI_DeclareHandle(local_string);
	KNI_GetParameterAsObject(4, uuid_string);
	KNI_GetParameterAsObject(5, name_string);
	KNI_GetParameterAsObject(6, peer_string);
	KNI_GetParameterAsObject(7, local_string);
	valid = string_param(uuid_string, uuid, sizeof(uuid)) &&
		string_param(name_string, name, sizeof(name)) &&
		string_param(peer_string, peer, sizeof(peer)) &&
		string_param(local_string, local, sizeof(local));
	KNI_EndHandles();
	if (!valid || token <= 0)
		KNI_ReturnInt(-2);

	for (;;) {
		state = fplinux_pm_bcc_state(token);
		if (state == FPLINUX_PM_BCC_FREE) {
			/* A callback may synchronously authorize on the thread
			 * that must finish this transition. It cannot wait for
			 * the presenter to retry after that same transition. */
			if (fplinux_pm_lf_display_transition())
				KNI_ReturnInt(-2);
			if (!fplinux_pm_bcc_begin(token, transport, channel,
						  peer, local, uuid, name))
				KNI_ReturnInt(-2);
			state = fplinux_pm_bcc_state(token);
		}
		if (state == FPLINUX_PM_BCC_WAITING) {
			if (midp_thread_wait(AMS_SIGNAL,
					     FPLINUX_PM_BCC_WAIT_DESCRIPTOR,
					     NULL) < 0) {
				fplinux_pm_bcc_cancel(token);
				KNI_ReturnInt(-1);
			}
			/* The VM re-enters this native; state may be final now. */
			KNI_ReturnInt(-1);
		}
		KNI_ReturnInt(java_result(fplinux_pm_bcc_take(token)));
	}
}

KNIEXPORT KNI_RETURNTYPE_VOID
Java_org_fplinux_phoneme_bluetooth_BccAuthority_cancel(void)
{
	int token = KNI_GetParameterAsInt(1);

	if (!fplinux_pm_bcc_cancel(token))
		fplinux_pm_bcc_cancel_later(token);
	KNI_ReturnVoid();
}

bool fplinux_pm_bcc_check_events(JVMSPI_BlockedThreadInfo *threads, int count)
{
	bool ready = false;

	if (fplinux_pm_bcc_has_final()) {
		midp_thread_signal_list(threads, count, AMS_SIGNAL,
					FPLINUX_PM_BCC_WAIT_DESCRIPTOR, 0);
		ready = true;
	}
	fplinux_pm_bcc_present_next();
	return ready;
}
