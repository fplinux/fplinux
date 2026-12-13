/* SPDX-License-Identifier: GPL-2.0-only */
/* fplinux-check: package-embedded */
/*
 * Local SDP registry bridge for the private org.fplinux.SdpRecords1
 * BlueZ interface. One private system-bus connection owns every record it
 * registers; its unique sender and the Java-provided object path select the
 * record. Closing the connection removes records still owned by it.
 *
 * The record is a canonical typed SDP attribute list: ServiceClassIDList,
 * L2CAP+RFCOMM ProtocolDescriptorList, PublicBrowseGroup,
 * BluetoothProfileDescriptorList and ServiceName. No legacy /run/sdp socket
 * and no invented attributes are used.
 */
#define _GNU_SOURCE

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dbus/dbus.h>

#include <commonKNIMacros.h>
#include <kni.h>

#include "fplinux-pm-bluetooth.h"
#include "fplinux-pm-sdp.h"
#include "port/network/network-internal.h"

/* Typed Register/Update wait for the kernel class write (HCI command timeout
 * 2 s, possibly queued behind other adapter class operations).  Keep the
 * D-Bus wait longer than the MGMT result so a timeout cannot race a later
 * publication/replacement. */
#define SDP_DBUS_TIMEOUT_MS 15000
#define SDP_TYPED_RECORD_MAX 65535

static DBusConnection *connection;

static bool ensure_connection(void)
{
	DBusError error;

	if (connection)
		return true;
	dbus_error_init(&error);
	connection = dbus_bus_get_private(DBUS_BUS_SYSTEM, &error);
	if (!connection) {
		dbus_error_free(&error);
		return false;
	}
	dbus_connection_set_exit_on_disconnect(connection, FALSE);
	return true;
}

static bool get_adapter_path(char *out, size_t capacity)
{
	const char *path = fplinux_pm_bluetooth_adapter_path();

	if (!path || strlen(path) + 1 > capacity)
		return false;
	memcpy(out, path, strlen(path) + 1);
	return true;
}

static DBusMessage *build_register(const char *adapter, const char *owner,
				   const uint8_t *record, size_t length,
				   uint32_t service_classes)
{
	DBusMessage *message;
	DBusMessageIter iter;
	DBusMessageIter array;

	message = dbus_message_new_method_call("org.bluez", "/org/bluez",
					       "org.fplinux.SdpRecords1",
					       "RegisterWithClasses");
	if (!message)
		return NULL;
	dbus_message_iter_init_append(message, &iter);
	if (!dbus_message_iter_append_basic(&iter, DBUS_TYPE_OBJECT_PATH,
					    &adapter) ||
	    !dbus_message_iter_append_basic(&iter, DBUS_TYPE_OBJECT_PATH,
					    &owner) ||
	    !dbus_message_iter_open_container(
		    &iter, DBUS_TYPE_ARRAY, DBUS_TYPE_BYTE_AS_STRING, &array) ||
	    !dbus_message_iter_append_fixed_array(&array, DBUS_TYPE_BYTE,
						  &record, (int)length) ||
	    !dbus_message_iter_close_container(&iter, &array) ||
	    !dbus_message_iter_append_basic(&iter, DBUS_TYPE_UINT32,
					    &service_classes)) {
		dbus_message_unref(message);
		return NULL;
	}
	return message;
}

bool fplinux_pm_sdp_register_record(const char *owner, const uint8_t *record,
				    size_t length, uint32_t service_classes,
				    uint32_t *handle, char *error_text,
				    size_t error_capacity)
{
	char adapter[128];
	DBusMessage *message = NULL;
	DBusMessage *reply = NULL;
	DBusError error;
	bool result = false;

	error_text[0] = '\0';
	if (!record || length == 0 || length > SDP_TYPED_RECORD_MAX ||
	    !ensure_connection() || !get_adapter_path(adapter, sizeof(adapter)))
		goto done;
	message =
		build_register(adapter, owner, record, length, service_classes);
	if (!message)
		goto done;
	dbus_error_init(&error);
	reply = dbus_connection_send_with_reply_and_block(
		connection, message, SDP_DBUS_TIMEOUT_MS, &error);
	if (!reply) {
		snprintf(error_text, error_capacity, "%s",
			 error.message ? error.message : "SDP register failed");
		dbus_error_free(&error);
		goto done;
	}
	if (!dbus_message_get_args(reply, &error, DBUS_TYPE_UINT32, handle,
				   DBUS_TYPE_INVALID)) {
		snprintf(error_text, error_capacity, "%s",
			 error.message ? error.message : "SDP register reply");
		dbus_error_free(&error);
		goto done;
	}
	result = true;

done:
	if (!result && !error_text[0])
		snprintf(error_text, error_capacity, "SDP record");
	if (reply)
		dbus_message_unref(reply);
	if (message)
		dbus_message_unref(message);
	return result;
}

bool fplinux_pm_sdp_update_record(const char *owner, int handle,
				  const uint8_t *record, size_t length,
				  uint32_t service_classes, char *error_text,
				  size_t error_capacity)
{
	char adapter[128];
	const char *adapter_path;
	DBusMessage *message = NULL;
	DBusMessage *reply = NULL;
	DBusMessageIter iter;
	DBusMessageIter array;
	DBusError error;
	dbus_uint32_t value = (dbus_uint32_t)handle;
	dbus_uint32_t classes = (dbus_uint32_t)service_classes;
	bool result = false;

	error_text[0] = '\0';
	if (!record || length == 0 || length > SDP_TYPED_RECORD_MAX ||
	    !ensure_connection() || !get_adapter_path(adapter, sizeof(adapter)))
		goto done;
	message = dbus_message_new_method_call("org.bluez", "/org/bluez",
					       "org.fplinux.SdpRecords1",
					       "UpdateWithClasses");
	if (!message)
		goto done;
	adapter_path = adapter;
	dbus_message_iter_init_append(message, &iter);
	if (!dbus_message_iter_append_basic(&iter, DBUS_TYPE_OBJECT_PATH,
					    &adapter_path) ||
	    !dbus_message_iter_append_basic(&iter, DBUS_TYPE_OBJECT_PATH,
					    &owner) ||
	    !dbus_message_iter_append_basic(&iter, DBUS_TYPE_UINT32, &value) ||
	    !dbus_message_iter_open_container(
		    &iter, DBUS_TYPE_ARRAY, DBUS_TYPE_BYTE_AS_STRING, &array) ||
	    /* libdbus dereferences the array pointer as a pointer-to-array. */
	    !dbus_message_iter_append_fixed_array(&array, DBUS_TYPE_BYTE,
						  &record, (int)length) ||
	    !dbus_message_iter_close_container(&iter, &array) ||
	    !dbus_message_iter_append_basic(&iter, DBUS_TYPE_UINT32,
					    &classes)) {
		dbus_message_unref(message);
		message = NULL;
		goto done;
	}
	dbus_error_init(&error);
	reply = dbus_connection_send_with_reply_and_block(
		connection, message, SDP_DBUS_TIMEOUT_MS, &error);
	if (!reply) {
		snprintf(error_text, error_capacity, "%s",
			 error.message ? error.message : "SDP update failed");
		dbus_error_free(&error);
		goto done;
	}
	dbus_message_unref(reply);
	result = true;

done:
	if (!result && !error_text[0])
		snprintf(error_text, error_capacity, "SDP record");
	if (message)
		dbus_message_unref(message);
	return result;
}

static bool call_remove(const char *owner, int handle, char *error_text,
			size_t error_capacity)
{
	char adapter[128];
	const char *adapter_path;
	DBusMessage *message = NULL;
	DBusMessage *reply;
	DBusMessageIter iter;
	DBusError error;
	dbus_uint32_t value = (dbus_uint32_t)handle;
	bool result = false;

	error_text[0] = '\0';
	if (!ensure_connection() || !get_adapter_path(adapter, sizeof(adapter)))
		goto done;
	adapter_path = adapter;
	message = dbus_message_new_method_call(
		"org.bluez", "/org/bluez", "org.fplinux.SdpRecords1", "Remove");
	if (!message)
		goto done;
	dbus_message_iter_init_append(message, &iter);
	if (!dbus_message_iter_append_basic(&iter, DBUS_TYPE_OBJECT_PATH,
					    &adapter_path) ||
	    !dbus_message_iter_append_basic(&iter, DBUS_TYPE_OBJECT_PATH,
					    &owner) ||
	    !dbus_message_iter_append_basic(&iter, DBUS_TYPE_UINT32, &value))
		goto done;
	dbus_error_init(&error);
	reply = dbus_connection_send_with_reply_and_block(
		connection, message, SDP_DBUS_TIMEOUT_MS, &error);
	if (!reply) {
		/* Remove of an already absent record is a successful close. */
		if (error.name &&
		    !strcmp(error.name, "org.bluez.Error.DoesNotExist")) {
			dbus_error_free(&error);
			result = true;
			goto done;
		}
		snprintf(error_text, error_capacity, "%s",
			 error.message ? error.message : "SDP remove failed");
		dbus_error_free(&error);
		goto done;
	}
	dbus_message_unref(reply);
	result = true;

done:
	if (!result && !error_text[0])
		snprintf(error_text, error_capacity, "SDP record");
	if (message)
		dbus_message_unref(message);
	return result;
}

KNIEXPORT KNI_RETURNTYPE_VOID
Java_org_fplinux_phoneme_bluetooth_SdpRecords_remove(void)
{
	char owner[128];
	char error[192];
	bool valid;
	int handle;

	KNI_StartHandles(1);
	KNI_DeclareHandle(owner_handle);
	KNI_GetParameterAsObject(1, owner_handle);
	valid = fplinux_pm_network_string(owner_handle, owner, sizeof(owner));
	KNI_EndHandles();
	handle = KNI_GetParameterAsInt(2);
	if (!valid || !call_remove(owner, handle, error, sizeof(error))) {
		KNI_ThrowNew("java/io/IOException",
			     valid ? error : "SDP remove text");
	}
	KNI_ReturnVoid();
}

static int read_typed_record(jobject handle, size_t *length, uint8_t **data)
{
	jsize size = KNI_GetArrayLength(handle);
	uint8_t *copy;

	if (size <= 0 || size > SDP_TYPED_RECORD_MAX)
		return -1;
	copy = malloc((size_t)size);
	if (!copy)
		return -2;
	KNI_GetRawArrayRegion(handle, 0, size, (jbyte *)copy);
	*length = (size_t)size;
	*data = copy;
	return 0;
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_SdpRecords_registerRecordWithClasses(void)
{
	char owner[128];
	char error[192];
	uint8_t *record = NULL;
	size_t length = 0;
	uint32_t handle = 0;
	uint32_t service_classes;
	bool valid;
	int status;

	KNI_StartHandles(2);
	KNI_DeclareHandle(owner_handle);
	KNI_DeclareHandle(record_handle);
	KNI_GetParameterAsObject(1, owner_handle);
	KNI_GetParameterAsObject(2, record_handle);
	valid = fplinux_pm_network_string(owner_handle, owner, sizeof(owner));
	status = (!valid || KNI_IsNullHandle(record_handle)) ?
			 -1 :
			 read_typed_record(record_handle, &length, &record);
	KNI_EndHandles();
	service_classes = (uint32_t)KNI_GetParameterAsInt(3);

	if (status == -2) {
		free(record);
		KNI_ThrowNew("java/lang/OutOfMemoryError", NULL);
		KNI_ReturnInt(0);
	}
	if (status < 0) {
		free(record);
		KNI_ThrowNew("java/lang/IllegalArgumentException",
			     "SDP typed record");
		KNI_ReturnInt(0);
	}
	if (!fplinux_pm_sdp_register_record(owner, record, length,
					    service_classes, &handle, error,
					    sizeof(error))) {
		free(record);
		KNI_ThrowNew("java/io/IOException", error);
		KNI_ReturnInt(0);
	}
	free(record);
	KNI_ReturnInt((int)handle);
}

KNIEXPORT KNI_RETURNTYPE_VOID
Java_org_fplinux_phoneme_bluetooth_SdpRecords_updateRecordWithClasses(void)
{
	char owner[128];
	char error[192];
	uint8_t *record = NULL;
	size_t length = 0;
	uint32_t service_classes;
	int handle;
	bool valid;
	int status;

	KNI_StartHandles(2);
	KNI_DeclareHandle(owner_handle);
	KNI_DeclareHandle(record_handle);
	KNI_GetParameterAsObject(1, owner_handle);
	KNI_GetParameterAsObject(3, record_handle);
	valid = fplinux_pm_network_string(owner_handle, owner, sizeof(owner));
	status = (!valid || KNI_IsNullHandle(record_handle)) ?
			 -1 :
			 read_typed_record(record_handle, &length, &record);
	handle = KNI_GetParameterAsInt(2);
	service_classes = (uint32_t)KNI_GetParameterAsInt(4);
	KNI_EndHandles();

	if (status == -2) {
		free(record);
		KNI_ThrowNew("java/lang/OutOfMemoryError", NULL);
		KNI_ReturnVoid();
	}
	if (status < 0) {
		free(record);
		KNI_ThrowNew("java/lang/IllegalArgumentException",
			     "SDP typed record");
		KNI_ReturnVoid();
	}
	if (!fplinux_pm_sdp_update_record(owner, handle, record, length,
					  service_classes, error,
					  sizeof(error))) {
		free(record);
		KNI_ThrowNew("java/io/IOException", error);
		KNI_ReturnVoid();
	}
	free(record);
	KNI_ReturnVoid();
}

void fplinux_pm_sdp_cleanup(void)
{
	if (!connection)
		return;
	dbus_connection_close(connection);
	dbus_connection_unref(connection);
	connection = NULL;
}
