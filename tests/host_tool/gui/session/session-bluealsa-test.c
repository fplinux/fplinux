/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <dbus/dbus.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>

#include "session-bluealsa.h"

static const char *const service = "org.bluealsa";
static const char *const manager = "org.freedesktop.DBus.ObjectManager";
static const char *const root = "/org/bluealsa";
static const char *const pcm_interface = "org.bluealsa.PCM1";
static const char *const speaker =
	"/org/bluealsa/hci0/dev_12_34_56_78_9A_BC/a2dpsrc/sink";
static const char *const headset =
	"/org/bluealsa/hci0/dev_23_45_67_89_AB_CD/a2dpsrc/sink";
static const char *const speaker_device =
	"/org/bluez/hci0/dev_12_34_56_78_9A_BC";
static const char *const headset_device =
	"/org/bluez/hci0/dev_23_45_67_89_AB_CD";
static const char *const speaker_address = "12:34:56:78:9a:bc";
static const char *const headset_address = "23:45:67:89:AB:CD";

static void append_property(DBusMessageIter *properties, const char *key,
			    const char *signature, int type, const void *value)
{
	DBusMessageIter entry, variant;

	assert(dbus_message_iter_open_container(
		properties, DBUS_TYPE_DICT_ENTRY, NULL, &entry));
	assert(dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key));
	assert(dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT,
						signature, &variant));
	assert(dbus_message_iter_append_basic(&variant, type, value));
	assert(dbus_message_iter_close_container(&entry, &variant));
	assert(dbus_message_iter_close_container(properties, &entry));
}

static void append_pcm(DBusMessageIter *object, const char *path,
		       const char *device, const char *transport,
		       const char *mode, const char *codec)
{
	DBusMessageIter interfaces, interface, properties;
	dbus_bool_t running = FALSE;

	assert(dbus_message_iter_append_basic(object, DBUS_TYPE_OBJECT_PATH,
					      &path));
	assert(dbus_message_iter_open_container(object, DBUS_TYPE_ARRAY,
						"{sa{sv}}", &interfaces));
	assert(dbus_message_iter_open_container(
		&interfaces, DBUS_TYPE_DICT_ENTRY, NULL, &interface));
	assert(dbus_message_iter_append_basic(&interface, DBUS_TYPE_STRING,
					      &pcm_interface));
	assert(dbus_message_iter_open_container(&interface, DBUS_TYPE_ARRAY,
						"{sv}", &properties));
	append_property(&properties, "Device", "o", DBUS_TYPE_OBJECT_PATH,
			&device);
	append_property(&properties, "Transport", "s", DBUS_TYPE_STRING,
			&transport);
	append_property(&properties, "Mode", "s", DBUS_TYPE_STRING, &mode);
	append_property(&properties, "Codec", "s", DBUS_TYPE_STRING, &codec);
	append_property(&properties, "Running", "b", DBUS_TYPE_BOOLEAN,
			&running);
	assert(dbus_message_iter_close_container(&interface, &properties));
	assert(dbus_message_iter_close_container(&interfaces, &interface));
	assert(dbus_message_iter_close_container(object, &interfaces));
}

static void send_message(DBusConnection *bus, DBusMessage *message)
{
	assert(dbus_connection_send(bus, message, NULL));
	dbus_connection_flush(bus);
	dbus_message_unref(message);
}

static DBusMessage *receive_snapshot_request(DBusConnection *peer)
{
	for (int attempt = 0; attempt < 20; ++attempt) {
		DBusMessage *message;

		assert(dbus_connection_read_write(peer, 100));
		while ((message = dbus_connection_pop_message(peer))) {
			if (dbus_message_is_method_call(message, manager,
							"GetManagedObjects")) {
				assert(dbus_message_has_path(message, root));
				return message;
			}
			dbus_message_unref(message);
		}
	}
	assert(!"BlueALSA did not receive GetManagedObjects");
	return NULL;
}

static void send_snapshot(DBusConnection *peer)
{
	DBusMessage *request = receive_snapshot_request(peer);
	DBusMessage *reply = dbus_message_new_method_return(request);
	DBusMessageIter args, array, object;

	assert(reply);
	dbus_message_unref(request);
	dbus_message_iter_init_append(reply, &args);
	assert(dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY,
						"{oa{sa{sv}}}", &array));
	assert(dbus_message_iter_open_container(&array, DBUS_TYPE_DICT_ENTRY,
						NULL, &object));
	append_pcm(&object, speaker, speaker_device, "A2DP-source", "sink",
		   "SBC");
	assert(dbus_message_iter_close_container(&array, &object));
	assert(dbus_message_iter_close_container(&args, &array));
	send_message(peer, reply);
}

static void reply_before_manager_is_exported(DBusConnection *peer)
{
	DBusMessage *request = receive_snapshot_request(peer);
	DBusMessage *reply =
		dbus_message_new_error(request, DBUS_ERROR_UNKNOWN_METHOD,
				       "Object manager is not registered");

	assert(reply);
	dbus_message_unref(request);
	send_message(peer, reply);
}

static void send_added(DBusConnection *peer, const char *transport,
		       const char *mode, const char *codec)
{
	DBusMessage *signal =
		dbus_message_new_signal(root, manager, "InterfacesAdded");
	DBusMessageIter args;

	assert(signal);
	dbus_message_iter_init_append(signal, &args);
	append_pcm(&args, headset, headset_device, transport, mode, codec);
	send_message(peer, signal);
}

static void send_removed(DBusConnection *peer)
{
	DBusMessage *signal =
		dbus_message_new_signal(root, manager, "InterfacesRemoved");
	const char *const *removed = &pcm_interface;

	assert(signal);
	assert(dbus_message_append_args(signal, DBUS_TYPE_OBJECT_PATH, &speaker,
					DBUS_TYPE_ARRAY, DBUS_TYPE_STRING,
					&removed, 1, DBUS_TYPE_INVALID));
	send_message(peer, signal);
}

static DBusConnection *claim_service(void)
{
	DBusConnection *peer = dbus_bus_get_private(DBUS_BUS_SYSTEM, NULL);

	assert(peer);
	assert(dbus_bus_request_name(peer, service, DBUS_NAME_FLAG_DO_NOT_QUEUE,
				     NULL) ==
	       DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER);
	return peer;
}

static void close_peer(DBusConnection *peer)
{
	dbus_connection_close(peer);
	dbus_connection_unref(peer);
}

static void dispatch(struct fplinux_session_bluealsa *monitor)
{
	struct pollfd bus = {
		.fd = fplinux_session_bluealsa_fd(monitor),
		.events = POLLIN,
	};

	assert(bus.fd >= 0);
	assert(poll(&bus, 1, 2000) == 1);
	fplinux_session_bluealsa_dispatch(monitor);
}

int main(void)
{
	DBusConnection *peer;
	struct fplinux_session_bluealsa *monitor =
		fplinux_session_bluealsa_create();

	assert(monitor);
	dispatch(monitor);
	assert(fplinux_session_bluealsa_known(monitor));
	assert(!fplinux_session_bluealsa_available(monitor, speaker_address));
	fplinux_session_bluealsa_destroy(monitor);

	peer = claim_service();
	monitor = fplinux_session_bluealsa_create();
	assert(monitor);
	assert(!fplinux_session_bluealsa_known(monitor));
	send_snapshot(peer);
	dispatch(monitor);
	assert(fplinux_session_bluealsa_known(monitor));
	assert(fplinux_session_bluealsa_available(monitor, speaker_address));
	assert(!fplinux_session_bluealsa_available(monitor,
						   "12:34:56:78:9A:BC0"));

	send_added(peer, "A2DP-sink", "sink", "SBC");
	dispatch(monitor);
	assert(!fplinux_session_bluealsa_available(monitor, headset_address));
	send_added(peer, "A2DP-source", "source", "SBC");
	dispatch(monitor);
	assert(!fplinux_session_bluealsa_available(monitor, headset_address));
	send_added(peer, "A2DP-source", "sink", "AAC");
	dispatch(monitor);
	assert(!fplinux_session_bluealsa_available(monitor, headset_address));

	send_added(peer, "A2DP-source", "sink", "SBC");
	dispatch(monitor);
	assert(fplinux_session_bluealsa_available(monitor, headset_address));
	send_removed(peer);
	dispatch(monitor);
	assert(!fplinux_session_bluealsa_available(monitor, speaker_address));
	assert(fplinux_session_bluealsa_available(monitor, headset_address));

	close_peer(peer);
	dispatch(monitor);
	assert(fplinux_session_bluealsa_known(monitor));
	assert(!fplinux_session_bluealsa_available(monitor, headset_address));
	peer = claim_service();
	dispatch(monitor);
	assert(!fplinux_session_bluealsa_known(monitor));
	reply_before_manager_is_exported(peer);
	dispatch(monitor);
	assert(fplinux_session_bluealsa_known(monitor));
	assert(!fplinux_session_bluealsa_available(monitor, headset_address));
	send_added(peer, "A2DP-source", "sink", "SBC");
	dispatch(monitor);
	assert(fplinux_session_bluealsa_available(monitor, headset_address));

	fplinux_session_bluealsa_destroy(monitor);
	close_peer(peer);
	puts("session bluealsa: OK");
	return 0;
}
