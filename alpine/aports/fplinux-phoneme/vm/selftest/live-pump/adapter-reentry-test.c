/* SPDX-License-Identifier: GPL-2.0-only */
/* fplinux-check: package-embedded */
#include <stdbool.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <kni.h>
#include <midp_thread.h>
#include "fplinux-bluez-adapter.h"
#include "fplinux-pm-acl.h"
#include "port/network/network-internal.h"

int Java_org_fplinux_phoneme_bluetooth_LinkSecurity_peerEncrypted0(void);
static bool ready;
static bool bad_local;
static int waits;
static int external;
static int exact_reads;
static int setter_calls;
static int live_fd;

struct fplinux_bluez_adapter *fplinux_bluez_adapter_open(
	const struct fplinux_bluez_adapter_listener *listener)
{
	(void)listener;
	return (struct fplinux_bluez_adapter *)1;
}
bool fplinux_bluez_adapter_connected(const struct fplinux_bluez_adapter *a)
{
	(void)a;
	return true;
}
void fplinux_bluez_adapter_connect(struct fplinux_bluez_adapter *a)
{
	(void)a;
}
void fplinux_bluez_adapter_dispatch(struct fplinux_bluez_adapter *a)
{
	(void)a;
}
bool fplinux_bluez_adapter_present(const struct fplinux_bluez_adapter *a)
{
	(void)a;
	return ready;
}
bool fplinux_bluez_adapter_discovery_owned(const struct fplinux_bluez_adapter *a)
{
	(void)a;
	return false;
}
bool fplinux_bluez_adapter_finished_discoverable(
	const struct fplinux_bluez_adapter *a)
{
	(void)a;
	return false;
}
int fplinux_bluez_adapter_error(const struct fplinux_bluez_adapter *a)
{
	(void)a;
	return 0;
}
size_t fplinux_bluez_adapter_device_count(const struct fplinux_bluez_adapter *a)
{
	(void)a;
	return 0;
}
const struct fplinux_bluez_device *
fplinux_bluez_adapter_device_at(const struct fplinux_bluez_adapter *a,
				size_t index)
{
	(void)a;
	(void)index;
	return NULL;
}
bool fplinux_bluez_adapter_powered(const struct fplinux_bluez_adapter *a)
{
	(void)a;
	return true;
}
bool fplinux_bluez_adapter_request_name(
	struct fplinux_bluez_adapter *a, const char *address, int timeout_ms,
	struct fplinux_bluez_name_result *result, fplinux_bluez_name_done done,
	void *context)
{
	(void)a;
	(void)address;
	(void)timeout_ms;
	(void)result;
	(void)done;
	(void)context;
	return false;
}
bool fplinux_bluez_adapter_name_pending(const struct fplinux_bluez_adapter *a)
{
	(void)a;
	return false;
}
void fplinux_bluez_adapter_cancel_name(struct fplinux_bluez_adapter *a)
{
	(void)a;
}
const char *fplinux_bluez_adapter_address(const struct fplinux_bluez_adapter *a)
{
	(void)a;
	return bad_local ? "invalid" : "10:20:30:40:50:60";
}
int midp_thread_wait(midpSignalType signal, int descriptor, void *result)
{
	(void)signal;
	(void)descriptor;
	(void)result;
	waits++;
	return 0;
}
static int read_acl(void *context, uint16_t *handle, uint32_t *bits)
{
	(void)context;
	exact_reads++;
	*handle = 7;
	*bits = FPLINUX_PM_LINK_ACL_AUTH | FPLINUX_PM_LINK_ACL_ENCRYPT;
	return FPLINUX_PM_LINK_QUERY_PRESENT;
}
static int identity(void *context, char local[13], char peer[13])
{
	(void)context;
	memcpy(local, "102030405060", 13);
	memcpy(peer, "001122334455", 13);
	return 0;
}
static int request(void *context)
{
	(void)context;
	setter_calls++;
	return 0;
}
static const struct fplinux_pm_live_ops ops = {
	.read_acl = read_acl,
	.identity = identity,
	.request = request,
};
int test_getsockopt(int fd, int level, int option, void *value,
		    socklen_t *length)
{
	if (fd != live_fd || level != 274 || option != 0x4002 || !value ||
	    !length || *length != 1) {
		errno = EINVAL;
		return -1;
	}
	*(uint8_t *)value = 0;
	*length = 1;
	return 0;
}
void fplinux_pm_tls_free(struct fplinux_pm_tls *tls, bool notify)
{
	(void)tls;
	(void)notify;
}
int fplinux_pm_acl_query_text(const char *local, const char *peer,
			      uint16_t *handle, uint32_t *bits,
			      const char **phase)
{
	(void)local;
	(void)peer;
	(void)handle;
	(void)phase;
	external++;
	*bits = FPLINUX_PM_ACL_ENCRYPT;
	return FPLINUX_PM_ACL_PRESENT;
}
int _KNI_push_handles(int n, _KNI_HandleInfo *info, jobject *handles)
{
	info->total_count = n;
	info->declared_count = 0;
	info->handles = handles;
	return 0;
}
void _KNI_pop_handles(_KNI_HandleInfo *info)
{
	(void)info;
}
void KNI_GetParameterAsObject(jint index, jobject handle)
{
	(void)index;
	*(jobject *)handle = (jobject)1;
}
jsize KNI_GetStringLength(jstring value)
{
	(void)value;
	return 12;
}
void KNI_GetStringRegion(jstring value, jsize offset, jsize n, jchar *out)
{
	const char *text = "001122334455";
	(void)value;
	for (jsize i = 0; i < n; i++)
		out[i] = (jchar)text[offset + i];
}
int main(void)
{
	int result;
	int pair[2];
	int id;
	ready = false;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_peerEncrypted0();
	if (result != 0 || waits != 1 || exact_reads || external)
		return 1;
	/* A pending endpoint appeared while the adapter wait was suspended. */
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) < 0)
		return 2;
	live_fd = pair[0];
	id = fplinux_pm_network_adopt_rfcomm(live_fd, NULL, NULL);
	if (!id)
		return 2;
	fplinux_pm_live_security_attach(id, &ops, NULL);
	ready = true;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_peerEncrypted0();
	if (result != 0 || exact_reads != 1 || external || setter_calls)
		return 2;
	fplinux_pm_network_close_endpoint(id);
	close(pair[1]);
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_peerEncrypted0();
	if (result != 1 || external != 1 || setter_calls)
		return 3;
	bad_local = true;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_peerEncrypted0();
	if (result != 0 || external != 1 || setter_calls)
		return 4;
	puts("ADAPTER-REENTRY pass=4 fail=0");
	return 0;
}
