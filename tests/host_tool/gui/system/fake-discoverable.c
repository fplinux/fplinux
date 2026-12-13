/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Small private org.bluez peer for the discoverable-mode client test.  It is
 * not BlueZ and never touches a controller.  It exports one adapter, the
 * standard Adapter1 properties used by the client, and the private
 * org.fplinux.Discoverable1 Mode property/SetMode method.
 */
#define _GNU_SOURCE
#include "fake-discoverable.h"

#include <assert.h>
#include <dbus/dbus.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ADAPTER_PATH "/org/bluez/hci0"
#define ADAPTER_INTERFACE "org.bluez.Adapter1"
#define PRIVATE_INTERFACE "org.fplinux.Discoverable1"
#define PROPERTIES "org.freedesktop.DBus.Properties"
#define OBJECT_MANAGER "org.freedesktop.DBus.ObjectManager"
#define BUS_NAME "org.bluez"

struct fake_discoverable {
	DBusConnection *connection;
	bool present;
	bool powered;
	bool connectable;
	bool pairable;
	bool discoverable;
	bool discovering;
	uint8_t mode;
	uint8_t configured_mode;
	uint32_t discoverable_timeout;
	uint32_t pairable_timeout;
	bool answer;
	bool silent;
	bool silent_discovery;
	bool held_start;
	DBusMessage *held_discovery;
	const char *error_name;
	DBusMessage *held;
	unsigned int set_mode_calls;
	unsigned int property_sets;
	unsigned int pairable_sets;
	unsigned int pairable_timeout_sets;
	unsigned int connectable_sets;
	unsigned int object_manager_calls;
	unsigned int mode_gets;
	unsigned int configured_gets;
	unsigned int discoverable_gets;
	uint8_t last_mode;
	uint16_t last_timeout;
};

static void append_value(DBusMessageIter *properties, const char *name,
			 int type, const void *value)
{
	DBusMessageIter entry, variant;
	char signature[] = { (char)type, '\0' };

	assert(dbus_message_iter_open_container(
		properties, DBUS_TYPE_DICT_ENTRY, NULL, &entry));
	assert(dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &name));
	assert(dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT,
						signature, &variant));
	assert(dbus_message_iter_append_basic(&variant, type, value));
	assert(dbus_message_iter_close_container(&entry, &variant));
	assert(dbus_message_iter_close_container(properties, &entry));
}

static void append_adapter_properties(DBusMessageIter *properties,
				      const struct fake_discoverable *fake)
{
	dbus_bool_t powered = fake->powered;
	dbus_bool_t connectable = fake->connectable;
	dbus_bool_t discoverable = fake->discoverable;
	dbus_bool_t pairable = fake->pairable;
	dbus_bool_t discovering = fake->discovering;
	const char *address = "10:20:30:40:50:60";
	const char *alias = "Test adapter";

	append_value(properties, "Powered", DBUS_TYPE_BOOLEAN, &powered);
	append_value(properties, "Connectable", DBUS_TYPE_BOOLEAN,
		     &connectable);
	append_value(properties, "Discoverable", DBUS_TYPE_BOOLEAN,
		     &discoverable);
	append_value(properties, "DiscoverableTimeout", DBUS_TYPE_UINT32,
		     &fake->discoverable_timeout);
	append_value(properties, "PairableTimeout", DBUS_TYPE_UINT32,
		     &fake->pairable_timeout);
	append_value(properties, "Pairable", DBUS_TYPE_BOOLEAN, &pairable);
	append_value(properties, "Discovering", DBUS_TYPE_BOOLEAN,
		     &discovering);
	append_value(properties, "Address", DBUS_TYPE_STRING, &address);
	append_value(properties, "Alias", DBUS_TYPE_STRING, &alias);
}

static DBusMessage *objects_reply(DBusMessage *call,
				  const struct fake_discoverable *fake)
{
	DBusMessage *reply = dbus_message_new_method_return(call);
	DBusMessageIter objects, array, object, interfaces, entry, properties;
	const char *path = ADAPTER_PATH;
	const char *adapter = ADAPTER_INTERFACE;
	const char *private = PRIVATE_INTERFACE;
	dbus_uint32_t mode = fake->mode;
	dbus_uint32_t configured = fake->configured_mode;

	assert(reply);
	dbus_message_iter_init_append(reply, &objects);
	assert(dbus_message_iter_open_container(&objects, DBUS_TYPE_ARRAY,
						"{oa{sa{sv}}}", &array));
	if (!fake->present) {
		assert(dbus_message_iter_close_container(&objects, &array));
		return reply;
	}
	assert(dbus_message_iter_open_container(&array, DBUS_TYPE_DICT_ENTRY,
						NULL, &object));
	assert(dbus_message_iter_append_basic(&object, DBUS_TYPE_OBJECT_PATH,
					      &path));
	assert(dbus_message_iter_open_container(&object, DBUS_TYPE_ARRAY,
						"{sa{sv}}", &interfaces));
	assert(dbus_message_iter_open_container(
		&interfaces, DBUS_TYPE_DICT_ENTRY, NULL, &entry));
	assert(dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING,
					      &adapter));
	assert(dbus_message_iter_open_container(&entry, DBUS_TYPE_ARRAY, "{sv}",
						&properties));
	append_adapter_properties(&properties, fake);
	assert(dbus_message_iter_close_container(&entry, &properties));
	assert(dbus_message_iter_close_container(&interfaces, &entry));
	assert(dbus_message_iter_open_container(
		&interfaces, DBUS_TYPE_DICT_ENTRY, NULL, &entry));
	assert(dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING,
					      &private));
	assert(dbus_message_iter_open_container(&entry, DBUS_TYPE_ARRAY, "{sv}",
						&properties));
	append_value(&properties, "Mode", DBUS_TYPE_UINT32, &mode);
	append_value(&properties, "ConfiguredMode", DBUS_TYPE_UINT32,
		     &configured);
	assert(dbus_message_iter_close_container(&entry, &properties));
	assert(dbus_message_iter_close_container(&interfaces, &entry));
	assert(dbus_message_iter_close_container(&object, &interfaces));
	assert(dbus_message_iter_close_container(&array, &object));
	assert(dbus_message_iter_close_container(&objects, &array));
	return reply;
}

static DBusMessage *property_reply(DBusMessage *call,
				   struct fake_discoverable *fake)
{
	const char *interface, *property;
	DBusMessage *reply;
	DBusMessageIter arguments, variant;
	dbus_bool_t powered, connectable, discoverable, pairable, discovering;
	dbus_uint32_t timeout, mode, configured;
	const char *text;

	if (!fake->present)
		return dbus_message_new_error(
			call, "org.freedesktop.DBus.Error.UnknownObject",
			"Adapter removed");
	if (!dbus_message_get_args(call, NULL, DBUS_TYPE_STRING, &interface,
				   DBUS_TYPE_STRING, &property,
				   DBUS_TYPE_INVALID))
		return dbus_message_new_error(call, DBUS_ERROR_INVALID_ARGS,
					      "Property arguments");

	reply = dbus_message_new_method_return(call);
	assert(reply);
	dbus_message_iter_init_append(reply, &arguments);
	if (!strcmp(interface, PRIVATE_INTERFACE) &&
	    !strcmp(property, "Mode")) {
		fake->mode_gets++;
		mode = fake->mode;
		assert(dbus_message_iter_open_container(
			&arguments, DBUS_TYPE_VARIANT, "u", &variant));
		assert(dbus_message_iter_append_basic(&variant,
						      DBUS_TYPE_UINT32, &mode));
	} else if (!strcmp(interface, PRIVATE_INTERFACE) &&
		   !strcmp(property, "ConfiguredMode")) {
		fake->configured_gets++;
		configured = fake->configured_mode;
		assert(dbus_message_iter_open_container(
			&arguments, DBUS_TYPE_VARIANT, "u", &variant));
		assert(dbus_message_iter_append_basic(
			&variant, DBUS_TYPE_UINT32, &configured));
	} else if (!strcmp(interface, ADAPTER_INTERFACE)) {
		if (!strcmp(property, "Powered")) {
			powered = fake->powered;
			assert(dbus_message_iter_open_container(
				&arguments, DBUS_TYPE_VARIANT, "b", &variant));
			assert(dbus_message_iter_append_basic(
				&variant, DBUS_TYPE_BOOLEAN, &powered));
		} else if (!strcmp(property, "Connectable")) {
			connectable = fake->connectable;
			assert(dbus_message_iter_open_container(
				&arguments, DBUS_TYPE_VARIANT, "b", &variant));
			assert(dbus_message_iter_append_basic(
				&variant, DBUS_TYPE_BOOLEAN, &connectable));
		} else if (!strcmp(property, "Discoverable")) {
			fake->discoverable_gets++;
			discoverable = fake->discoverable;
			assert(dbus_message_iter_open_container(
				&arguments, DBUS_TYPE_VARIANT, "b", &variant));
			assert(dbus_message_iter_append_basic(
				&variant, DBUS_TYPE_BOOLEAN, &discoverable));
		} else if (!strcmp(property, "DiscoverableTimeout")) {
			timeout = fake->discoverable_timeout;
			assert(dbus_message_iter_open_container(
				&arguments, DBUS_TYPE_VARIANT, "u", &variant));
			assert(dbus_message_iter_append_basic(
				&variant, DBUS_TYPE_UINT32, &timeout));
		} else if (!strcmp(property, "PairableTimeout")) {
			timeout = fake->pairable_timeout;
			assert(dbus_message_iter_open_container(
				&arguments, DBUS_TYPE_VARIANT, "u", &variant));
			assert(dbus_message_iter_append_basic(
				&variant, DBUS_TYPE_UINT32, &timeout));
		} else if (!strcmp(property, "Pairable")) {
			pairable = fake->pairable;
			assert(dbus_message_iter_open_container(
				&arguments, DBUS_TYPE_VARIANT, "b", &variant));
			assert(dbus_message_iter_append_basic(
				&variant, DBUS_TYPE_BOOLEAN, &pairable));
		} else if (!strcmp(property, "Discovering")) {
			discovering = FALSE;
			assert(dbus_message_iter_open_container(
				&arguments, DBUS_TYPE_VARIANT, "b", &variant));
			assert(dbus_message_iter_append_basic(
				&variant, DBUS_TYPE_BOOLEAN, &discovering));
		} else if (!strcmp(property, "Address")) {
			text = "10:20:30:40:50:60";
			assert(dbus_message_iter_open_container(
				&arguments, DBUS_TYPE_VARIANT, "s", &variant));
			assert(dbus_message_iter_append_basic(
				&variant, DBUS_TYPE_STRING, &text));
		} else if (!strcmp(property, "Alias")) {
			text = "Test adapter";
			assert(dbus_message_iter_open_container(
				&arguments, DBUS_TYPE_VARIANT, "s", &variant));
			assert(dbus_message_iter_append_basic(
				&variant, DBUS_TYPE_STRING, &text));
		} else {
			dbus_message_unref(reply);
			return dbus_message_new_error(
				call, DBUS_ERROR_UNKNOWN_PROPERTY,
				"Property not modeled");
		}
	} else {
		dbus_message_unref(reply);
		return dbus_message_new_error(call,
					      DBUS_ERROR_UNKNOWN_INTERFACE,
					      "Interface not modeled");
	}
	assert(dbus_message_iter_close_container(&arguments, &variant));
	return reply;
}

static void send_message(struct fake_discoverable *fake, DBusMessage *message)
{
	if (!message)
		return;
	dbus_connection_send(fake->connection, message, NULL);
	dbus_message_unref(message);
	dbus_connection_flush(fake->connection);
}

static void signal_properties(struct fake_discoverable *fake,
			      const char *interface, const char *name, int type,
			      const void *value)
{
	DBusMessage *signal = dbus_message_new_signal(ADAPTER_PATH, PROPERTIES,
						      "PropertiesChanged");
	DBusMessageIter arguments, properties, invalidated;

	assert(signal);
	dbus_message_iter_init_append(signal, &arguments);
	assert(dbus_message_iter_append_basic(&arguments, DBUS_TYPE_STRING,
					      &interface));
	assert(dbus_message_iter_open_container(&arguments, DBUS_TYPE_ARRAY,
						"{sv}", &properties));
	append_value(&properties, name, type, value);
	assert(dbus_message_iter_close_container(&arguments, &properties));
	assert(dbus_message_iter_open_container(&arguments, DBUS_TYPE_ARRAY,
						"s", &invalidated));
	assert(dbus_message_iter_close_container(&arguments, &invalidated));
	send_message(fake, signal);
}

static void signal_bool(struct fake_discoverable *fake, const char *interface,
			const char *name, bool value)
{
	dbus_bool_t boolean = value;

	signal_properties(fake, interface, name, DBUS_TYPE_BOOLEAN, &boolean);
}

static void signal_mode(struct fake_discoverable *fake)
{
	dbus_uint32_t mode = fake->mode;

	signal_properties(fake, PRIVATE_INTERFACE, "Mode", DBUS_TYPE_UINT32,
			  &mode);
}

static void signal_configured_mode(struct fake_discoverable *fake)
{
	dbus_uint32_t mode = fake->configured_mode;

	signal_properties(fake, PRIVATE_INTERFACE, "ConfiguredMode",
			  DBUS_TYPE_UINT32, &mode);
}

static void apply_mode(struct fake_discoverable *fake, uint8_t mode)
{
	bool was_discoverable = fake->discoverable;
	bool was_connectable = fake->connectable;
	uint8_t was_configured = fake->configured_mode;

	fake->mode = mode;
	fake->discoverable = mode != 0;
	/* The JSR-82 path never turns Connectable off. */
	if (mode != 0 && !fake->connectable)
		fake->connectable = true;
	if (mode != 2)
		fake->configured_mode = mode;
	if (was_connectable != fake->connectable)
		signal_bool(fake, ADAPTER_INTERFACE, "Connectable",
			    fake->connectable);
	if (was_discoverable != fake->discoverable)
		signal_bool(fake, ADAPTER_INTERFACE, "Discoverable",
			    fake->discoverable);
	if (was_configured != fake->configured_mode)
		signal_configured_mode(fake);
	signal_mode(fake);
}

static DBusMessage *set_mode(struct fake_discoverable *fake, DBusMessage *call)
{
	dbus_uint32_t mode, timeout;

	if (!dbus_message_get_args(call, NULL, DBUS_TYPE_UINT32, &mode,
				   DBUS_TYPE_UINT32, &timeout,
				   DBUS_TYPE_INVALID))
		return dbus_message_new_error(call, DBUS_ERROR_INVALID_ARGS,
					      "SetMode arguments");
	fake->set_mode_calls++;
	fake->last_mode = (uint8_t)mode;
	fake->last_timeout = (uint16_t)timeout;
	if (fake->error_name) {
		send_message(fake,
			     dbus_message_new_error(call, fake->error_name,
						    "Deliberate error"));
		return NULL;
	}
	if (fake->silent) {
		fake->held = dbus_message_ref(call);
		return NULL;
	}
	if (!fake->answer) {
		DBusMessage *reply = dbus_message_new_method_return(call);
		dbus_bool_t applied = FALSE;

		assert(reply);
		assert(dbus_message_append_args(reply, DBUS_TYPE_BOOLEAN,
						&applied, DBUS_TYPE_INVALID));
		send_message(fake, reply);
		return NULL;
	}
	if (mode > 2 || (mode == 2 && timeout == 0)) {
		send_message(fake,
			     dbus_message_new_error(
				     call, "org.bluez.Error.InvalidArguments",
				     "Invalid discoverable mode"));
		return NULL;
	}
	apply_mode(fake, (uint8_t)mode);
	{
		DBusMessage *reply = dbus_message_new_method_return(call);
		dbus_bool_t applied = TRUE;

		assert(reply);
		assert(dbus_message_append_args(reply, DBUS_TYPE_BOOLEAN,
						&applied, DBUS_TYPE_INVALID));
		send_message(fake, reply);
	}
	return NULL;
}

static DBusMessage *set_property(struct fake_discoverable *fake,
				 DBusMessage *call)
{
	DBusMessageIter arguments, value;
	const char *interface, *property;
	dbus_bool_t boolean;

	fake->property_sets++;
	if (!dbus_message_iter_init(call, &arguments))
		return dbus_message_new_error(call, DBUS_ERROR_INVALID_ARGS,
					      "Set arguments");
	dbus_message_iter_get_basic(&arguments, &interface);
	if (!dbus_message_iter_next(&arguments))
		return dbus_message_new_error(call, DBUS_ERROR_INVALID_ARGS,
					      "Set interface");
	dbus_message_iter_get_basic(&arguments, &property);
	if (!dbus_message_iter_next(&arguments) ||
	    dbus_message_iter_get_arg_type(&arguments) != DBUS_TYPE_VARIANT)
		return dbus_message_new_error(call, DBUS_ERROR_INVALID_ARGS,
					      "Set value");
	dbus_message_iter_recurse(&arguments, &value);
	if (!strcmp(interface, ADAPTER_INTERFACE) &&
	    !strcmp(property, "Discoverable")) {
		if (dbus_message_iter_get_arg_type(&value) != DBUS_TYPE_BOOLEAN)
			return dbus_message_new_error(
				call, DBUS_ERROR_INVALID_ARGS, "Not boolean");
		dbus_message_iter_get_basic(&value, &boolean);
		fake->discoverable = boolean;
		fake->mode = boolean ? 1 : 0;
		fake->configured_mode = fake->mode;
		fake->connectable = boolean;
		signal_bool(fake, ADAPTER_INTERFACE, "Discoverable", boolean);
		signal_bool(fake, ADAPTER_INTERFACE, "Connectable", boolean);
		signal_configured_mode(fake);
		signal_mode(fake);
		send_message(fake, dbus_message_new_method_return(call));
		return NULL;
	}
	if (!strcmp(interface, ADAPTER_INTERFACE) &&
	    !strcmp(property, "Pairable")) {
		fake->pairable_sets++;
		if (dbus_message_iter_get_arg_type(&value) != DBUS_TYPE_BOOLEAN)
			return dbus_message_new_error(
				call, DBUS_ERROR_INVALID_ARGS, "Not boolean");
		dbus_message_iter_get_basic(&value, &boolean);
		fake->pairable = boolean;
		signal_bool(fake, ADAPTER_INTERFACE, "Pairable", boolean);
		send_message(fake, dbus_message_new_method_return(call));
		return NULL;
	}
	if (!strcmp(interface, ADAPTER_INTERFACE) &&
	    !strcmp(property, "Connectable")) {
		fake->connectable_sets++;
		if (dbus_message_iter_get_arg_type(&value) != DBUS_TYPE_BOOLEAN)
			return dbus_message_new_error(
				call, DBUS_ERROR_INVALID_ARGS, "Not boolean");
		dbus_message_iter_get_basic(&value, &boolean);
		fake->connectable = boolean;
		signal_bool(fake, ADAPTER_INTERFACE, "Connectable", boolean);
		send_message(fake, dbus_message_new_method_return(call));
		return NULL;
	}
	if (!strcmp(interface, ADAPTER_INTERFACE) &&
	    !strcmp(property, "DiscoverableTimeout")) {
		dbus_uint32_t timeout;

		if (dbus_message_iter_get_arg_type(&value) != DBUS_TYPE_UINT32)
			return dbus_message_new_error(
				call, DBUS_ERROR_INVALID_ARGS, "Not uint32");
		dbus_message_iter_get_basic(&value, &timeout);
		fake->discoverable_timeout = timeout;
		signal_properties(fake, ADAPTER_INTERFACE,
				  "DiscoverableTimeout", DBUS_TYPE_UINT32,
				  &timeout);
		send_message(fake, dbus_message_new_method_return(call));
		return NULL;
	}
	if (!strcmp(interface, ADAPTER_INTERFACE) &&
	    !strcmp(property, "PairableTimeout")) {
		dbus_uint32_t timeout;

		if (dbus_message_iter_get_arg_type(&value) != DBUS_TYPE_UINT32)
			return dbus_message_new_error(
				call, DBUS_ERROR_INVALID_ARGS, "Not uint32");
		dbus_message_iter_get_basic(&value, &timeout);
		fake->pairable_timeout = timeout;
		fake->pairable_timeout_sets++;
		signal_properties(fake, ADAPTER_INTERFACE, "PairableTimeout",
				  DBUS_TYPE_UINT32, &timeout);
		send_message(fake, dbus_message_new_method_return(call));
		return NULL;
	}
	return dbus_message_new_error(call, DBUS_ERROR_UNKNOWN_PROPERTY,
				      "Property not modeled");
}

static DBusHandlerResult filter(DBusConnection *connection,
				DBusMessage *message, void *data)
{
	struct fake_discoverable *fake = data;

	(void)connection;
	if (dbus_message_get_type(message) != DBUS_MESSAGE_TYPE_METHOD_CALL)
		return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
	if (!strcmp(dbus_message_get_path(message), "/") &&
	    !strcmp(dbus_message_get_interface(message), OBJECT_MANAGER) &&
	    !strcmp(dbus_message_get_member(message), "GetManagedObjects")) {
		fake->object_manager_calls++;
		send_message(fake, objects_reply(message, fake));
		return DBUS_HANDLER_RESULT_HANDLED;
	}
	if (!strcmp(dbus_message_get_path(message), ADAPTER_PATH) &&
	    !strcmp(dbus_message_get_interface(message), ADAPTER_INTERFACE) &&
	    !strcmp(dbus_message_get_member(message), "SetDiscoveryFilter")) {
		send_message(fake, dbus_message_new_method_return(message));
		return DBUS_HANDLER_RESULT_HANDLED;
	}
	if (!strcmp(dbus_message_get_path(message), ADAPTER_PATH) &&
	    !strcmp(dbus_message_get_interface(message), ADAPTER_INTERFACE) &&
	    (!strcmp(dbus_message_get_member(message), "StartDiscovery") ||
	     !strcmp(dbus_message_get_member(message), "StopDiscovery"))) {
		bool start = !strcmp(dbus_message_get_member(message),
				     "StartDiscovery");

		if (fake->silent_discovery) {
			fake->held_start = start;
			fake->held_discovery = dbus_message_ref(message);
			return DBUS_HANDLER_RESULT_HANDLED;
		}
		fake->discovering = start;
		signal_bool(fake, ADAPTER_INTERFACE, "Discovering", start);
		send_message(fake, dbus_message_new_method_return(message));
		return DBUS_HANDLER_RESULT_HANDLED;
	}
	if (!strcmp(dbus_message_get_path(message), ADAPTER_PATH) &&
	    !strcmp(dbus_message_get_interface(message), PROPERTIES)) {
		if (!strcmp(dbus_message_get_member(message), "Get")) {
			send_message(fake, property_reply(message, fake));
			return DBUS_HANDLER_RESULT_HANDLED;
		}
		if (!strcmp(dbus_message_get_member(message), "Set")) {
			send_message(fake, set_property(fake, message));
			return DBUS_HANDLER_RESULT_HANDLED;
		}
	}
	if (!strcmp(dbus_message_get_path(message), ADAPTER_PATH) &&
	    !strcmp(dbus_message_get_interface(message), PRIVATE_INTERFACE) &&
	    !strcmp(dbus_message_get_member(message), "SetMode")) {
		send_message(fake, set_mode(fake, message));
		return DBUS_HANDLER_RESULT_HANDLED;
	}
	return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

struct fake_discoverable *fake_discoverable_start(void)
{
	struct fake_discoverable *fake = calloc(1, sizeof(*fake));
	DBusError error;

	assert(fake);
	dbus_error_init(&error);
	fake->connection = dbus_bus_get_private(DBUS_BUS_SYSTEM, &error);
	if (!fake->connection) {
		fprintf(stderr, "fake bus: %s\n",
			error.message ? error.message : "unavailable");
		dbus_error_free(&error);
		free(fake);
		return NULL;
	}
	dbus_error_free(&error);
	dbus_connection_set_exit_on_disconnect(fake->connection, FALSE);
	assert(dbus_connection_add_filter(fake->connection, filter, fake,
					  NULL));
	assert(dbus_bus_request_name(fake->connection, BUS_NAME,
				     DBUS_NAME_FLAG_DO_NOT_QUEUE, &error) ==
	       DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER);
	fake->powered = true;
	fake->present = true;
	fake->connectable = true;
	fake->pairable = true;
	fake->discoverable = true;
	fake->mode = 1;
	fake->configured_mode = 1;
	fake->discoverable_timeout = 180;
	fake->pairable_timeout = 120;
	fake->answer = true;
	fake->last_mode = 1;
	return fake;
}

void fake_discoverable_stop(struct fake_discoverable *fake)
{
	if (!fake)
		return;
	if (fake->held)
		dbus_message_unref(fake->held);
	if (fake->held_discovery)
		dbus_message_unref(fake->held_discovery);
	dbus_connection_close(fake->connection);
	dbus_connection_unref(fake->connection);
	free(fake);
}

void fake_discoverable_pump(struct fake_discoverable *fake)
{
	dbus_connection_read_write(fake->connection, 0);
	while (dbus_connection_dispatch(fake->connection) ==
	       DBUS_DISPATCH_DATA_REMAINS) {
	}
}

void fake_discoverable_set_external(struct fake_discoverable *fake,
				    bool discoverable)
{
	fake->discoverable = discoverable;
	fake->mode = discoverable ? 1 : 0;
	fake->configured_mode = fake->mode;
	fake->connectable = discoverable;
	signal_bool(fake, ADAPTER_INTERFACE, "Discoverable", discoverable);
	signal_bool(fake, ADAPTER_INTERFACE, "Connectable", discoverable);
	signal_configured_mode(fake);
	signal_mode(fake);
}

void fake_discoverable_set_configured_mode(struct fake_discoverable *fake,
					   uint8_t mode)
{
	fake->configured_mode = mode;
	signal_configured_mode(fake);
}

void fake_discoverable_set_timeout(struct fake_discoverable *fake,
				   uint32_t timeout)
{
	fake->discoverable_timeout = timeout;
	signal_properties(fake, ADAPTER_INTERFACE, "DiscoverableTimeout",
			  DBUS_TYPE_UINT32, &timeout);
}

void fake_discoverable_set_pairable_timeout(struct fake_discoverable *fake,
					    uint32_t timeout)
{
	fake->pairable_timeout = timeout;
	signal_properties(fake, ADAPTER_INTERFACE, "PairableTimeout",
			  DBUS_TYPE_UINT32, &timeout);
}

void fake_discoverable_set_connectable(struct fake_discoverable *fake,
				       bool connectable)
{
	fake->connectable = connectable;
	signal_bool(fake, ADAPTER_INTERFACE, "Connectable", connectable);
}

void fake_discoverable_remove_adapter(struct fake_discoverable *fake,
				      bool private_only)
{
	DBusMessage *signal = dbus_message_new_signal("/", OBJECT_MANAGER,
						      "InterfacesRemoved");
	DBusMessageIter arguments, names;
	const char *path = ADAPTER_PATH;
	const char *adapter = ADAPTER_INTERFACE;
	const char *private = PRIVATE_INTERFACE;

	assert(signal);
	dbus_message_iter_init_append(signal, &arguments);
	assert(dbus_message_iter_append_basic(&arguments, DBUS_TYPE_OBJECT_PATH,
					      &path));
	assert(dbus_message_iter_open_container(&arguments, DBUS_TYPE_ARRAY,
						"s", &names));
	if (!private_only)
		assert(dbus_message_iter_append_basic(&names, DBUS_TYPE_STRING,
						      &adapter));
	assert(dbus_message_iter_append_basic(&names, DBUS_TYPE_STRING,
					      &private));
	assert(dbus_message_iter_close_container(&arguments, &names));
	send_message(fake, signal);
	if (!private_only)
		fake->present = false;
}

void fake_discoverable_add_adapter(struct fake_discoverable *fake)
{
	DBusMessage *signal =
		dbus_message_new_signal("/", OBJECT_MANAGER, "InterfacesAdded");
	DBusMessageIter arguments, interfaces, entry, properties;
	const char *path = ADAPTER_PATH;
	const char *adapter = ADAPTER_INTERFACE;
	const char *private = PRIVATE_INTERFACE;
	dbus_uint32_t mode = fake->mode;
	dbus_uint32_t configured = fake->configured_mode;

	assert(signal);
	fake->present = true;
	dbus_message_iter_init_append(signal, &arguments);
	assert(dbus_message_iter_append_basic(&arguments, DBUS_TYPE_OBJECT_PATH,
					      &path));
	assert(dbus_message_iter_open_container(&arguments, DBUS_TYPE_ARRAY,
						"{sa{sv}}", &interfaces));
	assert(dbus_message_iter_open_container(
		&interfaces, DBUS_TYPE_DICT_ENTRY, NULL, &entry));
	assert(dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING,
					      &adapter));
	assert(dbus_message_iter_open_container(&entry, DBUS_TYPE_ARRAY, "{sv}",
						&properties));
	append_adapter_properties(&properties, fake);
	assert(dbus_message_iter_close_container(&entry, &properties));
	assert(dbus_message_iter_close_container(&interfaces, &entry));
	assert(dbus_message_iter_open_container(
		&interfaces, DBUS_TYPE_DICT_ENTRY, NULL, &entry));
	assert(dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING,
					      &private));
	assert(dbus_message_iter_open_container(&entry, DBUS_TYPE_ARRAY, "{sv}",
						&properties));
	append_value(&properties, "Mode", DBUS_TYPE_UINT32, &mode);
	append_value(&properties, "ConfiguredMode", DBUS_TYPE_UINT32,
		     &configured);
	assert(dbus_message_iter_close_container(&entry, &properties));
	assert(dbus_message_iter_close_container(&interfaces, &entry));
	assert(dbus_message_iter_close_container(&arguments, &interfaces));
	send_message(fake, signal);
}

void fake_discoverable_expire(struct fake_discoverable *fake, uint8_t mode)
{
	apply_mode(fake, mode);
}

void fake_discoverable_set_powered(struct fake_discoverable *fake, bool powered)
{
	fake->powered = powered;
	if (!powered) {
		fake->discoverable = false;
		fake->mode = 0;
		fake->connectable = false;
	}
	signal_bool(fake, ADAPTER_INTERFACE, "Powered", powered);
	if (!powered) {
		signal_bool(fake, ADAPTER_INTERFACE, "Discoverable", false);
		signal_bool(fake, ADAPTER_INTERFACE, "Connectable", false);
		signal_mode(fake);
	}
}

void fake_discoverable_set_pairable(struct fake_discoverable *fake,
				    bool pairable)
{
	fake->pairable = pairable;
	signal_bool(fake, ADAPTER_INTERFACE, "Pairable", pairable);
}

void fake_discoverable_set_answer(struct fake_discoverable *fake, bool answer,
				  bool silent)
{
	fake->answer = answer;
	fake->silent = silent;
	fake->error_name = NULL;
}

void fake_discoverable_set_answer_error(struct fake_discoverable *fake,
					const char *name)
{
	fake->error_name = name;
	fake->silent = false;
}

void fake_discoverable_set_silent_discovery(struct fake_discoverable *fake,
					    bool silent)
{
	fake->silent_discovery = silent;
}

bool fake_discoverable_has_held_discovery(const struct fake_discoverable *fake)
{
	return fake->held_discovery != NULL;
}

void fake_discoverable_release_discovery(struct fake_discoverable *fake)
{
	bool start;

	if (!fake->held_discovery)
		return;
	start = fake->held_start;
	fake->discovering = start;
	signal_bool(fake, ADAPTER_INTERFACE, "Discovering", start);
	send_message(fake,
		     dbus_message_new_method_return(fake->held_discovery));
	dbus_message_unref(fake->held_discovery);
	fake->held_discovery = NULL;
}

void fake_discoverable_release_silent(struct fake_discoverable *fake,
				      bool answer)
{
	DBusMessage *reply;

	if (!fake->held)
		return;
	if (answer) {
		dbus_bool_t applied = TRUE;

		reply = dbus_message_new_method_return(fake->held);
		assert(reply);
		assert(dbus_message_append_args(reply, DBUS_TYPE_BOOLEAN,
						&applied, DBUS_TYPE_INVALID));
	} else {
		reply = dbus_message_new_error(fake->held,
					       "org.bluez.Error.Failed",
					       "Deliberate failure");
	}
	send_message(fake, reply);
	dbus_message_unref(fake->held);
	fake->held = NULL;
}

bool fake_discoverable_pairable(const struct fake_discoverable *fake)
{
	return fake->pairable;
}

bool fake_discoverable_discoverable(const struct fake_discoverable *fake)
{
	return fake->discoverable;
}

bool fake_discoverable_connectable(const struct fake_discoverable *fake)
{
	return fake->connectable;
}

uint32_t fake_discoverable_timeout(const struct fake_discoverable *fake)
{
	return fake->discoverable_timeout;
}

uint32_t
fake_discoverable_pairable_timeout(const struct fake_discoverable *fake)
{
	return fake->pairable_timeout;
}

unsigned int
fake_discoverable_set_mode_calls(const struct fake_discoverable *fake)
{
	return fake->set_mode_calls;
}

unsigned int
fake_discoverable_property_sets(const struct fake_discoverable *fake)
{
	return fake->property_sets;
}

unsigned int
fake_discoverable_pairable_sets(const struct fake_discoverable *fake)
{
	return fake->pairable_sets;
}

unsigned int
fake_discoverable_pairable_timeout_sets(const struct fake_discoverable *fake)
{
	return fake->pairable_timeout_sets;
}

unsigned int
fake_discoverable_connectable_sets(const struct fake_discoverable *fake)
{
	return fake->connectable_sets;
}

unsigned int
fake_discoverable_object_manager_calls(const struct fake_discoverable *fake)
{
	return fake->object_manager_calls;
}

unsigned int fake_discoverable_mode_gets(const struct fake_discoverable *fake)
{
	return fake->mode_gets;
}

unsigned int
fake_discoverable_discoverable_gets(const struct fake_discoverable *fake)
{
	return fake->discoverable_gets;
}

uint8_t fake_discoverable_last_mode(const struct fake_discoverable *fake)
{
	return fake->last_mode;
}

uint16_t fake_discoverable_last_timeout(const struct fake_discoverable *fake)
{
	return fake->last_timeout;
}
