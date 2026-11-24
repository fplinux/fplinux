/* SPDX-License-Identifier: GPL-2.0-only */
#include "session-bluealsa.h"

#include <dbus/dbus.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "fplinux-audio-control.h"

#define BLUEALSA_SERVICE "org.bluealsa"
#define BLUEALSA_PATH "/org/bluealsa"
#define BLUEALSA_PCM "org.bluealsa.PCM1"
#define OBJECT_MANAGER "org.freedesktop.DBus.ObjectManager"

struct playback_pcm {
	struct playback_pcm *next;
	char address[FPLINUX_AUDIO_BLUETOOTH_ADDRESS_BYTES];
	char path[];
};

struct fplinux_session_bluealsa {
	DBusConnection *bus;
	struct playback_pcm *pcms;
	char owner[DBUS_MAXIMUM_NAME_LENGTH + 1];
	dbus_uint32_t snapshot_serial;
	uint64_t arrivals;
	bool known;
};

static void clear_pcms(struct fplinux_session_bluealsa *monitor)
{
	while (monitor->pcms) {
		struct playback_pcm *pcm = monitor->pcms;

		monitor->pcms = pcm->next;
		free(pcm);
	}
}

static void remove_pcm(struct fplinux_session_bluealsa *monitor,
		       const char *path)
{
	struct playback_pcm **link = &monitor->pcms;

	while (*link) {
		struct playback_pcm *pcm = *link;

		if (!strcmp(path, pcm->path)) {
			*link = pcm->next;
			free(pcm);
			return;
		}
		link = &pcm->next;
	}
}

static const char *property(DBusMessageIter *properties, const char *name,
			    int type)
{
	DBusMessageIter fields;

	dbus_message_iter_recurse(properties, &fields);
	for (; dbus_message_iter_get_arg_type(&fields) == DBUS_TYPE_DICT_ENTRY;
	     dbus_message_iter_next(&fields)) {
		DBusMessageIter entry, value;
		const char *key, *text;

		dbus_message_iter_recurse(&fields, &entry);
		dbus_message_iter_get_basic(&entry, &key);
		if (strcmp(key, name))
			continue;
		dbus_message_iter_next(&entry);
		dbus_message_iter_recurse(&entry, &value);
		if (dbus_message_iter_get_arg_type(&value) != type)
			return NULL;
		dbus_message_iter_get_basic(&value, &text);
		return text;
	}
	return NULL;
}

static bool parse_device(const char *device, char *address)
{
	const char *component = device ? strrchr(device, '/') : NULL;

	if (!component || strncmp(component, "/dev_", 5) ||
	    strlen(component + 5) != FPLINUX_AUDIO_BLUETOOTH_ADDRESS_BYTES - 1)
		return false;
	strcpy(address, component + 5);
	for (size_t i = 2; i < FPLINUX_AUDIO_BLUETOOTH_ADDRESS_BYTES - 1;
	     i += 3) {
		if (address[i] != '_')
			return false;
		address[i] = ':';
	}
	return fplinux_audio_bluetooth_address_valid(address);
}

static void add_pcm(struct fplinux_session_bluealsa *monitor, const char *path,
		    DBusMessageIter *properties)
{
	const char *device =
		property(properties, "Device", DBUS_TYPE_OBJECT_PATH);
	const char *transport =
		property(properties, "Transport", DBUS_TYPE_STRING);
	const char *mode = property(properties, "Mode", DBUS_TYPE_STRING);
	const char *codec = property(properties, "Codec", DBUS_TYPE_STRING);
	char address[FPLINUX_AUDIO_BLUETOOTH_ADDRESS_BYTES];
	struct playback_pcm *pcm;

	remove_pcm(monitor, path);
	if (!transport || strcmp(transport, "A2DP-source") || !mode ||
	    strcmp(mode, "sink") || !codec || strcmp(codec, "SBC") ||
	    !parse_device(device, address))
		return;
	pcm = malloc(sizeof(*pcm) + strlen(path) + 1);
	if (!pcm)
		return;
	strcpy(pcm->address, address);
	strcpy(pcm->path, path);
	pcm->next = monitor->pcms;
	monitor->pcms = pcm;
	++monitor->arrivals;
}

static void add_object(struct fplinux_session_bluealsa *monitor,
		       DBusMessageIter object)
{
	DBusMessageIter interfaces;
	const char *path;

	dbus_message_iter_get_basic(&object, &path);
	dbus_message_iter_next(&object);
	dbus_message_iter_recurse(&object, &interfaces);
	for (; dbus_message_iter_get_arg_type(&interfaces) ==
	       DBUS_TYPE_DICT_ENTRY;
	     dbus_message_iter_next(&interfaces)) {
		DBusMessageIter entry;
		const char *name;

		dbus_message_iter_recurse(&interfaces, &entry);
		dbus_message_iter_get_basic(&entry, &name);
		if (!strcmp(name, BLUEALSA_PCM)) {
			dbus_message_iter_next(&entry);
			add_pcm(monitor, path, &entry);
			return;
		}
	}
}

static void remove_object(struct fplinux_session_bluealsa *monitor,
			  DBusMessageIter object)
{
	const char *path, *name;
	DBusMessageIter interfaces;

	dbus_message_iter_get_basic(&object, &path);
	dbus_message_iter_next(&object);
	dbus_message_iter_recurse(&object, &interfaces);
	for (; dbus_message_iter_get_arg_type(&interfaces) == DBUS_TYPE_STRING;
	     dbus_message_iter_next(&interfaces)) {
		dbus_message_iter_get_basic(&interfaces, &name);
		if (!strcmp(name, BLUEALSA_PCM)) {
			remove_pcm(monitor, path);
			return;
		}
	}
}

static void request_snapshot(struct fplinux_session_bluealsa *monitor)
{
	DBusMessage *message = dbus_message_new_method_call(
		monitor->owner[0] ? monitor->owner : BLUEALSA_SERVICE,
		BLUEALSA_PATH, OBJECT_MANAGER, "GetManagedObjects");

	if (!message)
		return;
	dbus_message_set_auto_start(message, FALSE);
	dbus_connection_send(monitor->bus, message, &monitor->snapshot_serial);
	dbus_message_unref(message);
}

static void read_snapshot(struct fplinux_session_bluealsa *monitor,
			  DBusMessage *message)
{
	const char *sender = dbus_message_get_sender(message);
	DBusMessageIter array, objects;

	if (dbus_message_has_sender(message, DBUS_SERVICE_DBUS) &&
	    (dbus_message_is_error(message, DBUS_ERROR_SERVICE_UNKNOWN) ||
	     dbus_message_is_error(message, DBUS_ERROR_NAME_HAS_NO_OWNER))) {
		monitor->known = true;
		return;
	}
	if (!sender || sender[0] != ':' ||
	    (monitor->owner[0] && strcmp(sender, monitor->owner)))
		return;
	/* BlueALSA exports the manager after acquiring its bus name and
	 * before it can add any PCMs.
	 */
	if (dbus_message_is_error(message, DBUS_ERROR_UNKNOWN_METHOD) ||
	    dbus_message_is_error(message, DBUS_ERROR_UNKNOWN_OBJECT)) {
		strcpy(monitor->owner, sender);
		monitor->known = true;
		return;
	}
	if (dbus_message_get_type(message) != DBUS_MESSAGE_TYPE_METHOD_RETURN ||
	    !dbus_message_has_signature(message, "a{oa{sa{sv}}}") ||
	    !dbus_message_iter_init(message, &array))
		return;
	strcpy(monitor->owner, sender);
	dbus_message_iter_recurse(&array, &objects);
	for (; dbus_message_iter_get_arg_type(&objects) == DBUS_TYPE_DICT_ENTRY;
	     dbus_message_iter_next(&objects)) {
		DBusMessageIter object;

		dbus_message_iter_recurse(&objects, &object);
		add_object(monitor, object);
	}
	monitor->known = true;
}

static void owner_changed(struct fplinux_session_bluealsa *monitor,
			  DBusMessage *message)
{
	const char *name, *old_owner, *new_owner;

	if (!dbus_message_get_args(message, NULL, DBUS_TYPE_STRING, &name,
				   DBUS_TYPE_STRING, &old_owner,
				   DBUS_TYPE_STRING, &new_owner,
				   DBUS_TYPE_INVALID) ||
	    strcmp(name, BLUEALSA_SERVICE))
		return;
	clear_pcms(monitor);
	/* A replacement owner must supply its own snapshot. */
	monitor->snapshot_serial = 0;
	monitor->known = !new_owner[0];
	strcpy(monitor->owner, new_owner);
	if (new_owner[0])
		request_snapshot(monitor);
}

static void dispatch_message(struct fplinux_session_bluealsa *monitor,
			     DBusMessage *message)
{
	DBusMessageIter object;

	if (monitor->snapshot_serial &&
	    dbus_message_get_reply_serial(message) ==
		    monitor->snapshot_serial) {
		monitor->snapshot_serial = 0;
		read_snapshot(monitor, message);
	} else if (dbus_message_is_signal(message, DBUS_INTERFACE_DBUS,
					  "NameOwnerChanged") &&
		   dbus_message_has_sender(message, DBUS_SERVICE_DBUS) &&
		   dbus_message_has_path(message, DBUS_PATH_DBUS)) {
		owner_changed(monitor, message);
	} else if (monitor->known && monitor->owner[0] &&
		   dbus_message_has_sender(message, monitor->owner) &&
		   dbus_message_has_path(message, BLUEALSA_PATH) &&
		   dbus_message_iter_init(message, &object)) {
		/* The playback daemon enables only SBC. Object lifetime tracks
		 * availability even while the stream is idle.
		 */
		if (dbus_message_is_signal(message, OBJECT_MANAGER,
					   "InterfacesAdded") &&
		    dbus_message_has_signature(message, "oa{sa{sv}}"))
			add_object(monitor, object);
		else if (dbus_message_is_signal(message, OBJECT_MANAGER,
						"InterfacesRemoved") &&
			 dbus_message_has_signature(message, "oas"))
			remove_object(monitor, object);
	}
}

struct fplinux_session_bluealsa *fplinux_session_bluealsa_create(void)
{
	struct fplinux_session_bluealsa *monitor = calloc(1, sizeof(*monitor));

	if (!monitor)
		return NULL;
	monitor->bus = dbus_bus_get_private(DBUS_BUS_SYSTEM, NULL);
	if (!monitor->bus)
		goto failed;
	dbus_connection_set_exit_on_disconnect(monitor->bus, FALSE);
	/* Queue the subscriptions before requesting the initial snapshot. */
	dbus_bus_add_match(monitor->bus,
			   "type='signal',sender='org.freedesktop.DBus',"
			   "path='/org/freedesktop/DBus',"
			   "interface='org.freedesktop.DBus',"
			   "member='NameOwnerChanged',arg0='" BLUEALSA_SERVICE
			   "'",
			   NULL);
	dbus_bus_add_match(monitor->bus,
			   "type='signal',sender='" BLUEALSA_SERVICE "',"
			   "path='" BLUEALSA_PATH "',interface='" OBJECT_MANAGER
			   "'",
			   NULL);
	request_snapshot(monitor);
	return monitor;

failed:
	fplinux_session_bluealsa_destroy(monitor);
	return NULL;
}

void fplinux_session_bluealsa_destroy(struct fplinux_session_bluealsa *monitor)
{
	if (!monitor)
		return;
	if (monitor->bus) {
		dbus_connection_close(monitor->bus);
		dbus_connection_unref(monitor->bus);
	}
	clear_pcms(monitor);
	free(monitor);
}

int fplinux_session_bluealsa_fd(const struct fplinux_session_bluealsa *monitor)
{
	int fd;

	if (!monitor || !dbus_connection_get_is_connected(monitor->bus) ||
	    !dbus_connection_get_unix_fd(monitor->bus, &fd))
		return -1;
	return fd;
}

void fplinux_session_bluealsa_dispatch(struct fplinux_session_bluealsa *monitor)
{
	DBusMessage *message;

	if (!monitor)
		return;
	dbus_connection_read_write(monitor->bus, 0);
	while ((message = dbus_connection_pop_message(monitor->bus))) {
		dispatch_message(monitor, message);
		dbus_message_unref(message);
	}
	if (!dbus_connection_get_is_connected(monitor->bus)) {
		clear_pcms(monitor);
		monitor->known = true;
	}
}

bool fplinux_session_bluealsa_known(
	const struct fplinux_session_bluealsa *monitor)
{
	return monitor && monitor->known;
}

bool fplinux_session_bluealsa_available(
	const struct fplinux_session_bluealsa *monitor, const char *address)
{
	if (!fplinux_session_bluealsa_known(monitor) || !address)
		return false;
	for (const struct playback_pcm *pcm = monitor->pcms; pcm;
	     pcm = pcm->next)
		if (!strcasecmp(address, pcm->address))
			return true;
	return false;
}

const char *fplinux_session_bluealsa_first_available(
	const struct fplinux_session_bluealsa *monitor)
{
	return fplinux_session_bluealsa_known(monitor) && monitor->pcms ?
		       monitor->pcms->address :
		       NULL;
}

uint64_t fplinux_session_bluealsa_arrivals(
	const struct fplinux_session_bluealsa *monitor)
{
	return monitor ? monitor->arrivals : 0;
}
