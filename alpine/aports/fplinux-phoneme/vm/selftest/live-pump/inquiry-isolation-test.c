/* SPDX-License-Identifier: GPL-2.0-only */
/* fplinux-check: package-embedded */
/*
 * Host live-pump regression for inquiry/discovery isolation.
 *
 * The real fplinux-pm-bluetooth.c and the real fplinux-pm-sdp-client.c are
 * compiled as separate production objects.  BlueZ is a generic per-connection
 * double; the test never asks which connection is inventory, name or
 * discovery.  An asynchronous StartDiscovery refusal is injected after the
 * request was accepted, and an accepted searchServices is expected to finish
 * with a record and COMPLETED.  Overflow with a busy stop must keep the
 * terminal hidden and release this client's lease before a second inquiry.
 */
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <kni.h>
#include <midp_thread.h>
#include <sni.h>

#include "fplinux-bluez-adapter.h"
#include "fplinux-pm-bluetooth.h"
#include "fplinux-pm-sdp.h"

#define CHECK(condition, ...)                                                \
	do {                                                                 \
		if (!(condition)) {                                          \
			fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
			fprintf(stderr, __VA_ARGS__);                        \
			fputc('\n', stderr);                                 \
			return 1;                                            \
		}                                                            \
	} while (0)

#define INQUIRY_DESCRIPTOR (INT_MIN + 0x4254)
#define EVENT_DEVICE 1
#define EVENT_COMPLETED 2
#define EVENT_SERVICE_RECORDS 3
#define EVENT_SERVICE_COMPLETED 4
#define RESULT_ERROR 7

/* ---- KNI doubles ---- */

static jint int_params[16];
static jboolean bool_params[16];
static jobject object_params[16];
static char exception_class[128];
static char exception_message[256];
static int event_type;
static int event_result;
static int inquiry_wakes;
static int notice_count;

static char address_handle;
static char uuid_array_handle;
static char uuid_element_handle;
static char attr_array_handle;
static char event_handle;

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

void KNI_GetParameterAsObject(jint index, jobject to_handle)
{
	*(jobject *)to_handle = object_params[index];
}

jint KNI_GetParameterAsInt(jint index)
{
	return int_params[index];
}

jboolean KNI_GetParameterAsBoolean(jint index)
{
	return bool_params[index];
}

jint KNI_ThrowNew(const char *name, const char *message)
{
	snprintf(exception_class, sizeof(exception_class), "%s",
		 name ? name : "");
	snprintf(exception_message, sizeof(exception_message), "%s",
		 message ? message : "");
	return 0;
}

void KNI_GetObjectClass(jobject object, jobject to_class)
{
	*(jobject *)to_class = object;
}

jfieldID KNI_GetFieldID(jclass klass, const char *name, const char *signature)
{
	(void)klass;
	(void)signature;
	if (!strcmp(name, "type"))
		return (jfieldID)1;
	if (!strcmp(name, "result"))
		return (jfieldID)2;
	return (jfieldID)3;
}

void KNI_SetIntField(jobject object, jfieldID field, jint value)
{
	(void)object;
	if ((intptr_t)field == 1)
		event_type = (int)value;
	else if ((intptr_t)field == 2)
		event_result = (int)value;
}

void KNI_SetObjectField(jobject object, jfieldID field, jobject value)
{
	(void)object;
	(void)field;
	(void)value;
}

void KNI_NewStringUTF(const char *text, jstring to_handle)
{
	(void)text;
	*(jobject *)to_handle = (jobject)1;
}

void KNI_NewString(const jchar *chars, jsize length, jstring to_handle)
{
	(void)chars;
	(void)length;
	*(jobject *)to_handle = (jobject)1;
}

jsize KNI_GetStringLength(jstring string)
{
	(void)string;
	return 12;
}

void KNI_GetStringRegion(jstring string, jsize offset, jsize count,
			 jchar *chars)
{
	const char *text = "001122334455";

	(void)string;
	for (jsize i = 0; i < count; i++)
		chars[i] = (jchar)text[offset + i];
}

jsize KNI_GetArrayLength(jarray array)
{
	jobject object = *(jobject *)array;

	if (object == (jobject)&uuid_array_handle)
		return 1;
	if (object == (jobject)&uuid_element_handle)
		return 2;
	if (object == (jobject)&attr_array_handle)
		return 2;
	return 0;
}

void KNI_GetObjectArrayElement(jobjectArray array, jsize index,
			       jobject to_handle)
{
	(void)array;
	(void)index;
	*(jobject *)to_handle = (jobject)&uuid_element_handle;
}

void KNI_GetRawArrayRegion(jarray array, jsize offset, jsize count,
			   jbyte *bytes)
{
	static const jbyte uuid[] = { 0x11, 0x01 };

	(void)array;
	(void)offset;
	for (jsize i = 0; i < count; i++)
		bytes[i] = uuid[i];
}

jint KNI_GetIntArrayElement(jintArray array, jsize index)
{
	(void)array;
	return index == 0 ? 0x0000 : 0x0001;
}

void *SNI_GetReentryData(int *size)
{
	(void)size;
	return NULL;
}

void SNI_NewArray(jint type, jint size, jarray handle)
{
	(void)type;
	(void)size;
	*(jobject *)handle = NULL;
}

int midp_thread_wait(midpSignalType waitingFor, int descriptor, void *result)
{
	(void)waitingFor;
	(void)descriptor;
	(void)result;
	return 0;
}

void midp_thread_signal(midpSignalType waitingFor, int descriptor, int status)
{
	(void)waitingFor;
	(void)descriptor;
	(void)status;
}

void midp_thread_signal_list(JVMSPI_BlockedThreadInfo *threads, int count,
			     midpSignalType waitingFor, int descriptor,
			     int status)
{
	(void)status;
	for (int i = 0; i < count; i++) {
		MidpReentryData *reentry = threads[i].reentry_data;

		if (reentry && reentry->waitingFor == waitingFor &&
		    reentry->descriptor == descriptor &&
		    descriptor == INQUIRY_DESCRIPTOR)
			inquiry_wakes++;
	}
}

/* ---- Generic BlueZ connection doubles ---- */

#define FAKE_COUNT 8

struct fake_adapter {
	bool used;
	bool present;
	bool powered;
	bool connectable;
	bool pending;
	bool discovering;
	bool owned;
	bool stop_hold;
	bool stop_held;
	bool discoverable_finished;
	int error;
	int filter_calls;
	int start_calls;
	int stop_attempts;
	int stop_sends;
	int enable_calls;
};

static struct fake_adapter fakes[FAKE_COUNT];
static struct fplinux_bluez_adapter_listener listeners[FAKE_COUNT];
static bool hold_start;
static bool refuse_filter;
static int refuse_error;

static struct fake_adapter *fake(const struct fplinux_bluez_adapter *adapter)
{
	return (struct fake_adapter *)(void *)adapter;
}

struct fplinux_bluez_adapter *fplinux_bluez_adapter_open(
	const struct fplinux_bluez_adapter_listener *listener)
{
	for (int i = 0; i < FAKE_COUNT; i++) {
		if (fakes[i].used)
			continue;
		memset(&fakes[i], 0, sizeof(fakes[i]));
		fakes[i].used = true;
		fakes[i].present = true;
		fakes[i].powered = true;
		fakes[i].connectable = true;
		if (listener)
			listeners[i] = *listener;
		return (struct fplinux_bluez_adapter *)&fakes[i];
	}
	return NULL;
}

void fplinux_bluez_adapter_close(struct fplinux_bluez_adapter *adapter)
{
	if (adapter)
		fake(adapter)->used = false;
}

void fplinux_bluez_adapter_connect(struct fplinux_bluez_adapter *adapter)
{
	(void)adapter;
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

bool fplinux_bluez_adapter_connected(const struct fplinux_bluez_adapter *a)
{
	(void)a;
	return true;
}

void fplinux_bluez_adapter_dispatch(struct fplinux_bluez_adapter *a)
{
	(void)a;
}

bool fplinux_bluez_adapter_present(const struct fplinux_bluez_adapter *a)
{
	return a && fake(a)->present;
}

bool fplinux_bluez_adapter_powered(const struct fplinux_bluez_adapter *a)
{
	return a && fake(a)->powered;
}

const char *fplinux_bluez_adapter_path(const struct fplinux_bluez_adapter *a)
{
	(void)a;
	return "/org/bluez/hci0";
}

bool fplinux_bluez_adapter_connectable(const struct fplinux_bluez_adapter *a)
{
	return a && fake(a)->connectable;
}

const char *fplinux_bluez_adapter_address(const struct fplinux_bluez_adapter *a)
{
	(void)a;
	return "10:20:30:40:50:60";
}

const char *fplinux_bluez_adapter_owner(const struct fplinux_bluez_adapter *a)
{
	(void)a;
	return "org.bluez";
}

bool fplinux_bluez_adapter_pending(const struct fplinux_bluez_adapter *a)
{
	return a && fake(a)->pending;
}

bool fplinux_bluez_adapter_enable_connections(struct fplinux_bluez_adapter *a,
					      int timeout_ms)
{
	(void)timeout_ms;
	fake(a)->enable_calls++;
	fake(a)->connectable = true;
	fake(a)->error = 0;
	return true;
}

const char *fplinux_bluez_adapter_name(const struct fplinux_bluez_adapter *a)
{
	(void)a;
	return "Test adapter";
}

enum fplinux_bluez_visibility
fplinux_bluez_adapter_visibility(const struct fplinux_bluez_adapter *a)
{
	(void)a;
	return FPLINUX_BLUEZ_VISIBLE_ALWAYS;
}

bool fplinux_bluez_adapter_finished_discoverable(
	const struct fplinux_bluez_adapter *a)
{
	return a && fake(a)->discoverable_finished;
}

bool fplinux_bluez_adapter_set_discoverable_mode(
	struct fplinux_bluez_adapter *a,
	enum fplinux_bluez_discoverable_mode mode, uint16_t timeout_seconds,
	int timeout_ms)
{
	(void)mode;
	(void)timeout_seconds;
	(void)timeout_ms;
	if (fake(a)->pending) {
		fake(a)->error = EBUSY;
		return false;
	}
	fake(a)->pending = true;
	fake(a)->discoverable_finished = false;
	fake(a)->error = 0;
	return true;
}

bool fplinux_bluez_adapter_discovering(const struct fplinux_bluez_adapter *a)
{
	return a && fake(a)->discovering;
}

bool fplinux_bluez_adapter_discovery_owned(const struct fplinux_bluez_adapter *a)
{
	return a && fake(a)->owned;
}

int fplinux_bluez_adapter_error(const struct fplinux_bluez_adapter *a)
{
	return a ? fake(a)->error : 0;
}

bool fplinux_bluez_adapter_set_discovery(struct fplinux_bluez_adapter *a,
					 bool discover, int timeout_ms)
{
	(void)timeout_ms;
	if (discover) {
		if (fake(a)->pending) {
			fake(a)->error = EBUSY;
			return false;
		}
		if (hold_start) {
			fake(a)->pending = true;
			fake(a)->error = 0;
			return true;
		}
		fake(a)->start_calls++;
		fake(a)->owned = true;
		fake(a)->discovering = true;
		fake(a)->error = 0;
		return true;
	}
	fake(a)->stop_attempts++;
	if (fake(a)->pending) {
		fake(a)->error = EBUSY;
		return false;
	}
	if (fake(a)->stop_hold) {
		fake(a)->stop_sends++;
		fake(a)->stop_held = true;
		fake(a)->pending = true;
		fake(a)->error = 0;
		return true;
	}
	fake(a)->stop_sends++;
	fake(a)->owned = false;
	fake(a)->discovering = false;
	fake(a)->error = 0;
	return true;
}

bool fplinux_bluez_adapter_set_discovery_transport(
	struct fplinux_bluez_adapter *a, const char *transport, int timeout_ms)
{
	(void)transport;
	(void)timeout_ms;
	fake(a)->filter_calls++;
	if (refuse_filter) {
		fake(a)->error = refuse_error;
		return false;
	}
	fake(a)->error = 0;
	return true;
}

/* ---- SDP registry and ACL doubles ---- */

void fplinux_pm_sdp_cleanup(void)
{
}

int fplinux_pm_acl_query_text(const char *local, const char *peer,
			      uint16_t *handle, uint32_t *bits,
			      const char **phase)
{
	(void)local;
	(void)peer;
	(void)handle;
	(void)bits;
	(void)phase;
	return -1;
}

struct fplinux_pm_tls;

void fplinux_pm_tls_free(struct fplinux_pm_tls *tls, bool notify)
{
	(void)tls;
	(void)notify;
}

static void radio_off_notice(void *context)
{
	(void)context;
	notice_count++;
}

/* ---- Product entries and event helpers ---- */

extern int Java_org_fplinux_phoneme_bluetooth_Bluetooth_startInquiry0(void);
extern int Java_org_fplinux_phoneme_bluetooth_Bluetooth_setDiscoverable0(void);
extern int Java_com_sun_midp_io_j2me_btspp_NativeRfcomm_ensureConnectable(void);
extern void Java_org_fplinux_phoneme_bluetooth_Bluetooth_initEvent0(void);
extern int Java_org_fplinux_phoneme_bluetooth_Bluetooth_nextEvent0(void);
extern int Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceSearch0(void);

static int start_inquiry(void)
{
	exception_class[0] = '\0';
	exception_message[0] = '\0';
	return Java_org_fplinux_phoneme_bluetooth_Bluetooth_startInquiry0();
}

static int pump_events_with_waiters(void)
{
	static MidpReentryData wait = {
		.waitingFor = AMS_SIGNAL,
		.descriptor = INQUIRY_DESCRIPTOR,
	};
	static JVMSPI_BlockedThreadInfo thread = {
		.reentry_data = &wait,
		.reentry_data_size = sizeof(wait),
	};

	return fplinux_pm_bluetooth_check_events(&thread, 1) ? 1 : 0;
}

static int pump_events(void)
{
	return fplinux_pm_bluetooth_check_events(NULL, 0) ? 1 : 0;
}

static void emit_device(unsigned int index)
{
	char address[13];

	snprintf(address, sizeof(address), "0200000000%02X",
		 (unsigned)(index & 0xff));
	for (int i = 0; i < FAKE_COUNT; i++) {
		if (listeners[i].device_found) {
			listeners[i].device_found(address, 0x5a020c, -40,
						  listeners[i].context);
			return;
		}
	}
}

static int next_event(void)
{
	object_params[1] = (jobject)&event_handle;
	event_type = 0;
	event_result = -1;
	if (!Java_org_fplinux_phoneme_bluetooth_Bluetooth_nextEvent0())
		return 0;
	return event_type;
}

static void reset_product(void)
{
	fplinux_pm_bluetooth_cancel();
	fplinux_pm_bluetooth_cleanup();
	memset(fakes, 0, sizeof(fakes));
	memset(listeners, 0, sizeof(listeners));
	hold_start = false;
	refuse_filter = false;
	refuse_error = 0;
	exception_class[0] = '\0';
	exception_message[0] = '\0';
	event_type = 0;
	event_result = -1;
	inquiry_wakes = 0;
	notice_count = 0;
	object_params[1] = (jobject)&event_handle;
}

static bool any_owned(void)
{
	for (int i = 0; i < FAKE_COUNT; i++)
		if (fakes[i].owned)
			return true;
	return false;
}

static int total_stop_sends(void)
{
	int count = 0;

	for (int i = 0; i < FAKE_COUNT; i++)
		count += fakes[i].stop_sends;
	return count;
}

static void complete_async_refusal(int error)
{
	hold_start = false;
	for (int i = 0; i < FAKE_COUNT; i++) {
		if (!fakes[i].used)
			continue;
		fakes[i].pending = false;
		fakes[i].owned = false;
		fakes[i].discovering = false;
		fakes[i].error = error;
	}
}

/* ---- Real SDP peer ---- */

static int sdp_pair[2] = { -1, -1 };

int test_socket(int domain, int type, int protocol)
{
	(void)domain;
	(void)type;
	(void)protocol;
	if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sdp_pair) < 0)
		return -1;
	return sdp_pair[0];
}

int test_connect(int fd, const struct sockaddr *address, socklen_t length)
{
	(void)fd;
	(void)address;
	(void)length;
	return 0;
}

static size_t put_be16(uint8_t *out, uint16_t value)
{
	out[0] = (uint8_t)(value >> 8);
	out[1] = (uint8_t)value;
	return 2;
}

static int start_sdp_search(void)
{
	object_params[1] = (jobject)&address_handle;
	object_params[2] = (jobject)&uuid_array_handle;
	object_params[3] = (jobject)&attr_array_handle;
	int_params[4] = 1;
	return Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceSearch0();
}

static int read_sdp_request(uint8_t *request, size_t capacity)
{
	struct pollfd descriptor = { .fd = sdp_pair[1], .events = POLLIN };
	ssize_t length;

	if (poll(&descriptor, 1, 1000) != 1)
		return -1;
	length = recv(sdp_pair[1], request, capacity, 0);
	return length < 0 ? -1 : (int)length;
}

static bool send_sdp_record(uint16_t tid)
{
	uint8_t attributes[32];
	uint8_t inner[64];
	uint8_t outer[80];
	uint8_t response[96];
	size_t attributes_length = 0;
	size_t inner_length;
	size_t outer_length;
	size_t parameter_length;
	size_t offset = 0;

	attributes[attributes_length++] = 0x09;
	attributes[attributes_length++] = 0x00;
	attributes[attributes_length++] = 0x00;
	attributes[attributes_length++] = 0x0a;
	attributes[attributes_length++] = 0x00;
	attributes[attributes_length++] = 0x00;
	attributes[attributes_length++] = 0x00;
	attributes[attributes_length++] = 0x01;
	attributes[attributes_length++] = 0x09;
	attributes[attributes_length++] = 0x00;
	attributes[attributes_length++] = 0x01;
	attributes[attributes_length++] = 0x09;
	attributes[attributes_length++] = 0x11;
	attributes[attributes_length++] = 0x01;

	inner[0] = 0x35;
	inner[1] = (uint8_t)attributes_length;
	memcpy(inner + 2, attributes, attributes_length);
	inner_length = 2 + attributes_length;

	outer[0] = 0x35;
	outer[1] = (uint8_t)inner_length;
	memcpy(outer + 2, inner, inner_length);
	outer_length = 2 + inner_length;

	parameter_length = 2 + outer_length + 1;
	response[offset++] = 0x07;
	offset += put_be16(response + offset, tid);
	offset += put_be16(response + offset, (uint16_t)parameter_length);
	offset += put_be16(response + offset, (uint16_t)outer_length);
	memcpy(response + offset, outer, outer_length);
	offset += outer_length;
	response[offset++] = 0x00;

	return send(sdp_pair[1], response, offset, MSG_NOSIGNAL) ==
	       (ssize_t)offset;
}

static void close_sdp(void)
{
	fplinux_pm_sdp_reset();
	if (sdp_pair[0] >= 0)
		close(sdp_pair[0]);
	if (sdp_pair[1] >= 0)
		close(sdp_pair[1]);
	sdp_pair[0] = sdp_pair[1] = -1;
}

/* ---- Scenarios ---- */

static int scenario_sdp_survives_async_refusal(void)
{
	uint8_t request[256];
	int length;
	int type;

	reset_product();
	fplinux_pm_bluetooth_set_notice(radio_off_notice, NULL);
	object_params[1] = (jobject)&event_handle;
	Java_org_fplinux_phoneme_bluetooth_Bluetooth_initEvent0();

	CHECK(start_sdp_search() == 0, "real serviceSearch0 starts");
	pump_events();
	pump_events();
	length = read_sdp_request(request, sizeof(request));
	CHECK(length >= 5, "real SDP request reached the peer");

	hold_start = true;
	CHECK(start_inquiry() == 0, "StartDiscovery is accepted then pends");
	complete_async_refusal(EIO);
	CHECK(start_inquiry() == 0,
	      "asynchronous StartDiscovery refusal aborts");
	CHECK(strcmp(exception_class,
		     "javax/bluetooth/BluetoothStateException") == 0,
	      "asynchronous refusal keeps BluetoothStateException");
	/* The SDP response arrives after the inquiry refusal. */
	CHECK(send_sdp_record((uint16_t)(request[1] << 8 | request[2])),
	      "peer wrote a real SDP record");
	pump_events();
	pump_events();

	type = next_event();
	CHECK(type == EVENT_SERVICE_RECORDS,
	      "servicesDiscovered is queued after refusal (type=%d)", type);
	type = next_event();
	CHECK(type == EVENT_SERVICE_COMPLETED,
	      "serviceSearchCompleted is queued after refusal (type=%d)", type);
	CHECK(event_result == 1,
	      "SDP completion is COMPLETED after refusal (code=%d)",
	      event_result);
	CHECK(fplinux_pm_bluetooth_service_ready(),
	      "accepted SDP transaction still sees a ready radio");

	/* Drain the SDP terminal from the product queue, if still retained. */
	(void)next_event();
	close_sdp();
	return 0;
}

static int scenario_overflow_releases_lease(void)
{
	int type;

	reset_product();
	object_params[1] = (jobject)&event_handle;
	Java_org_fplinux_phoneme_bluetooth_Bluetooth_initEvent0();
	CHECK(start_inquiry() == 1, "inquiry starts");
	CHECK(any_owned(), "inquiry owns a discovery lease");

	for (int i = 0; i < FAKE_COUNT; i++)
		if (fakes[i].used)
			fakes[i].pending = true;
	for (unsigned int i = 0; i < 65; i++)
		emit_device(i);
	pump_events();
	CHECK(total_stop_sends() == 0,
	      "StopDiscovery is not sent while the owner is busy");
	CHECK(notice_count == 0,
	      "EBUSY with powered=true is not treated as radio-off");

	for (int i = 0; i < 64; i++) {
		type = next_event();
		CHECK(type == EVENT_DEVICE, "device callback %d (type=%d)", i,
		      type);
	}
	type = next_event();
	CHECK(type == 0,
	      "INQUIRY_ERROR is hidden before StopDiscovery (type=%d)", type);
	inquiry_wakes = 0;
	pump_events_with_waiters();
	CHECK(inquiry_wakes == 0,
	      "dispatcher is not woken without a ready event (wakes=%d)",
	      inquiry_wakes);

	for (int i = 0; i < FAKE_COUNT; i++)
		if (fakes[i].used)
			fakes[i].pending = false;
	pump_events();
	pump_events();
	CHECK(total_stop_sends() == 1,
	      "StopDiscovery released this client's lease");
	CHECK(!any_owned(), "no discovery lease remains");
	type = next_event();
	CHECK(type == EVENT_COMPLETED && event_result == RESULT_ERROR,
	      "terminal is INQUIRY_ERROR after cleanup (type=%d result=%d)",
	      type, event_result);
	CHECK(start_inquiry() == 1, "a second inquiry starts after the error");
	return 0;
}

static int scenario_pending_stop(void)
{
	int type;

	reset_product();
	object_params[1] = (jobject)&event_handle;
	Java_org_fplinux_phoneme_bluetooth_Bluetooth_initEvent0();
	CHECK(start_inquiry() == 1, "inquiry starts for pending stop");
	for (int i = 0; i < FAKE_COUNT; i++)
		if (fakes[i].used)
			fakes[i].stop_hold = true;
	for (unsigned int i = 0; i < 65; i++)
		emit_device(i);
	pump_events();
	CHECK(total_stop_sends() == 1 && any_owned(),
	      "StopDiscovery was sent and its reply is held");
	for (int i = 0; i < 64; i++) {
		type = next_event();
		CHECK(type == EVENT_DEVICE, "pending-stop device %d", i);
	}
	type = next_event();
	CHECK(type == 0, "terminal is hidden while the stop reply is pending");
	inquiry_wakes = 0;
	pump_events_with_waiters();
	CHECK(inquiry_wakes == 0,
	      "dispatcher is not woken while the stop reply is pending");
	for (int i = 0; i < FAKE_COUNT; i++) {
		if (!fakes[i].used)
			continue;
		fakes[i].stop_hold = false;
		fakes[i].pending = false;
		fakes[i].owned = false;
		fakes[i].discovering = false;
	}
	pump_events();
	pump_events();
	type = next_event();
	CHECK(type == EVENT_COMPLETED && event_result == RESULT_ERROR,
	      "pending stop still delivers the terminal (type=%d result=%d)",
	      type, event_result);
	return 0;
}

static int scenario_enetdown_notice(void)
{
	reset_product();
	fplinux_pm_bluetooth_set_notice(radio_off_notice, NULL);
	refuse_filter = true;
	refuse_error = ENETDOWN;
	CHECK(start_inquiry() == 0, "ENETDOWN aborts the start");
	CHECK(strcmp(exception_message, "Bluetooth is off") == 0,
	      "ENETDOWN maps to the radio-off diagnostic (%s)",
	      exception_message);
	CHECK(notice_count == 1,
	      "ENETDOWN shows the radio-off notice (count=%d)", notice_count);
	return 0;
}

static int scenario_powered_false_with_ebusy(void)
{
	reset_product();
	fplinux_pm_bluetooth_set_notice(radio_off_notice, NULL);
	hold_start = true;
	CHECK(start_inquiry() == 0, "StartDiscovery is accepted then pends");
	for (int i = 0; i < FAKE_COUNT; i++) {
		if (!fakes[i].used)
			continue;
		fakes[i].pending = false;
		fakes[i].discovering = false;
		fakes[i].owned = false;
		fakes[i].error = EBUSY;
		fakes[i].powered = false;
	}
	hold_start = false;
	CHECK(start_inquiry() == 0,
	      "Powered=false plus EBUSY aborts the start");
	CHECK(strcmp(exception_message, "Bluetooth is off") == 0,
	      "powered-off EBUSY maps to the radio-off diagnostic (%s)",
	      exception_message);
	CHECK(notice_count == 1,
	      "powered-off EBUSY shows the radio-off notice (count=%d)",
	      notice_count);
	return 0;
}

static int scenario_connectable_after_refusal(void)
{
	int calls = 0;

	reset_product();
	hold_start = true;
	CHECK(start_inquiry() == 0, "StartDiscovery is accepted then pends");
	complete_async_refusal(EIO);
	CHECK(start_inquiry() == 0, "asynchronous refusal happens first");
	for (int i = 0; i < FAKE_COUNT; i++) {
		if (!fakes[i].used)
			continue;
		fakes[i].connectable = false;
		fakes[i].error = 0;
	}
	CHECK(Java_com_sun_midp_io_j2me_btspp_NativeRfcomm_ensureConnectable() ==
		      0,
	      "ensureConnectable proceeds after the refusal");
	for (int i = 0; i < FAKE_COUNT; i++)
		calls += fakes[i].enable_calls;
	CHECK(calls == 1, "ensureConnectable enabled connections (calls=%d)",
	      calls);
	return 0;
}

static int scenario_setmode_does_not_block_inquiry(void)
{
	reset_product();
	object_params[1] = (jobject)&event_handle;
	Java_org_fplinux_phoneme_bluetooth_Bluetooth_initEvent0();
	int_params[1] = FPLINUX_BLUEZ_DISCOVERABLE_LIMITED;
	int_params[2] = 60;
	CHECK(Java_org_fplinux_phoneme_bluetooth_Bluetooth_setDiscoverable0() ==
		      0,
	      "discoverable SetMode is pending");
	CHECK(start_inquiry() == 1,
	      "inquiry starts while SetMode is pending (isolation)");
	for (int i = 0; i < FAKE_COUNT; i++) {
		if (fakes[i].used) {
			fakes[i].pending = false;
			fakes[i].discoverable_finished = true;
		}
		if (listeners[i].finished)
			listeners[i].finished(true, listeners[i].context);
	}
	CHECK(Java_org_fplinux_phoneme_bluetooth_Bluetooth_setDiscoverable0() ==
		      1,
	      "SetMode completion survives the inquiry work");
	return 0;
}

static int scenario_radio_off_contract(void)
{
	int type;

	reset_product();
	object_params[1] = (jobject)&event_handle;
	Java_org_fplinux_phoneme_bluetooth_Bluetooth_initEvent0();
	CHECK(start_inquiry() == 1, "inquiry starts before radio-off");
	for (int i = 0; i < FAKE_COUNT; i++)
		if (fakes[i].used)
			fakes[i].powered = false;
	pump_events();
	CHECK(!fplinux_pm_bluetooth_service_ready(),
	      "radio-off still makes SDP readiness false");
	type = next_event();
	CHECK(type == EVENT_COMPLETED && event_result == RESULT_ERROR,
	      "radio-off still terminates with INQUIRY_ERROR (type=%d result=%d)",
	      type, event_result);
	return 0;
}

int main(int argc, char **argv)
{
	struct {
		const char *name;
		int (*run)(void);
	} scenarios[] = {
		{ "sdp", scenario_sdp_survives_async_refusal },
		{ "overflow", scenario_overflow_releases_lease },
		{ "pending-stop", scenario_pending_stop },
		{ "enetdown", scenario_enetdown_notice },
		{ "powered-ebusy", scenario_powered_false_with_ebusy },
		{ "connectable", scenario_connectable_after_refusal },
		{ "setmode", scenario_setmode_does_not_block_inquiry },
		{ "radio", scenario_radio_off_contract },
	};
	const char *only = argc > 1 ? argv[1] : NULL;
	size_t ran = 0;

	for (size_t i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
		if (only && strcmp(only, scenarios[i].name))
			continue;
		if (scenarios[i].run())
			return 1;
		ran++;
	}
	if (!ran) {
		fprintf(stderr, "unknown scenario: %s\n", only);
		return 2;
	}
	fprintf(stdout,
		"PASS inquiry-isolation sdp=record+completed overflow=lease+restart pending-stop=hidden enetdown=notice powered-ebusy=notice connectable=clean setmode=isolated radio=off\n");
	return 0;
}
