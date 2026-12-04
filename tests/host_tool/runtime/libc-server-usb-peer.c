// SPDX-License-Identifier: GPL-2.0-only
/* Deterministic USB peer for the bridge process; it does not access a device. */
#define _DEFAULT_SOURCE
#include <libusb-1.0/libusb.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int device_token;
static int other_address_token;
static int other_bus_token;
static int handle_token;
static int opens, closes, allocated, freed, not_ready, transfers, acknowledged;
static int opened_address, handle_open, config_live, list_live, lifetime_errors;
static int fread_size = -1, fread_requested, fread_high_speed, fread_complete;
static char fread_shape[10];
static unsigned long long waited_us;
static const char *scenario;

static void report(void)
{
	fprintf(stderr,
		"peer opens=%d closes=%d allocated=%d freed=%d not_ready=%d "
		"transfers=%d acknowledged=%d lifetime_errors=%d waited_us=%llu "
		"opened_address=%d list_live=%d fread_complete=%d\n",
		opens, closes, allocated, freed, not_ready, transfers,
		acknowledged, lifetime_errors, waited_us, opened_address,
		list_live, fread_complete);
}

int libusb_init(libusb_context **context)
{
	(void)context;
	scenario = getenv("BRIDGE_USB_SCENARIO");
	if (!scenario)
		abort();
	if (!strncmp(scenario, "fread-", 6)) {
		char speed[3];

		if (sscanf(scenario, "fread-%d-%d-%2[^-]-%9s", &fread_size,
			   &fread_requested, speed, fread_shape) != 4 ||
		    fread_size < 0 || fread_size > fread_requested ||
		    fread_requested > 12800 ||
		    (strcmp(fread_shape, "combined") &&
		     strcmp(fread_shape, "split") &&
		     strcmp(fread_shape, "split-zlp")))
			abort();
		fread_high_speed = !strcmp(speed, "hs");
	}
	atexit(report);
	return 0;
}

void libusb_exit(libusb_context *context)
{
	(void)context;
}

static libusb_device_handle *open_handle(void)
{
	if (handle_open || config_live)
		lifetime_errors++;
	handle_open = 1;
	opens++;
	return (libusb_device_handle *)&handle_token;
}

ssize_t libusb_get_device_list(libusb_context *context, libusb_device ***output)
{
	static libusb_device *devices[] = {
		(libusb_device *)&other_bus_token,
		(libusb_device *)&other_address_token,
		(libusb_device *)&device_token,
		NULL,
	};

	(void)context;
	if (list_live)
		lifetime_errors++;
	list_live = 1;
	*output = devices;
	return 3;
}

void libusb_free_device_list(libusb_device **devices, int unref)
{
	if (!devices || !list_live || !unref)
		lifetime_errors++;
	list_live = 0;
}

uint8_t libusb_get_bus_number(libusb_device *device)
{
	return device == (libusb_device *)&other_bus_token ? 8 : 7;
}

uint8_t libusb_get_device_address(libusb_device *device)
{
	return device == (libusb_device *)&other_address_token ? 14 : 16;
}

int libusb_get_device_descriptor(libusb_device *device,
				 struct libusb_device_descriptor *descriptor)
{
	descriptor->idVendor = 0x1782;
	descriptor->idProduct = 0x4d00;
	if (device == (libusb_device *)&device_token &&
	    !strcmp(scenario, "selected-other-identity"))
		descriptor->idProduct = 0x4d01;
	return 0;
}

int libusb_open(libusb_device *device, libusb_device_handle **handle)
{
	if (device != (libusb_device *)&device_token)
		abort();
	opened_address = libusb_get_device_address(device);
	*handle = open_handle();
	return 0;
}

libusb_device_handle *libusb_open_device_with_vid_pid(libusb_context *context,
						      uint16_t vendor,
						      uint16_t product)
{
	(void)context;
	if (vendor != 0x1782 || product != 0x4d00)
		abort();
	if ((!strcmp(scenario, "open-missing") && not_ready < 2) ||
	    !strcmp(scenario, "open-gone")) {
		not_ready++;
		return NULL;
	}
	return open_handle();
}

void libusb_close(libusb_device_handle *handle)
{
	if (handle != (libusb_device_handle *)&handle_token)
		abort();
	if (!handle_open || config_live)
		lifetime_errors++;
	handle_open = 0;
	closes++;
}

libusb_device *libusb_get_device(libusb_device_handle *handle)
{
	if (handle != (libusb_device_handle *)&handle_token)
		abort();
	return (libusb_device *)&device_token;
}

int libusb_get_config_descriptor(libusb_device *device, uint8_t index,
				 struct libusb_config_descriptor **output)
{
	static struct libusb_endpoint_descriptor endpoints[] = {
		{ .bEndpointAddress = 0x81,
		  .bmAttributes = 2,
		  .wMaxPacketSize = 64 },
		{ .bEndpointAddress = 0x02,
		  .bmAttributes = 2,
		  .wMaxPacketSize = 64 },
	};
	static struct libusb_interface_descriptor alternate = {
		.bInterfaceNumber = 0,
		.bNumEndpoints = 2,
		.endpoint = endpoints,
	};
	static struct libusb_interface interface = {
		.altsetting = &alternate,
		.num_altsetting = 1,
	};
	static struct libusb_config_descriptor config = {
		.bNumInterfaces = 1,
		.interface = &interface,
	};

	if (device != (libusb_device *)&device_token || index != 0)
		abort();
	if (!strcmp(scenario, "descriptor-missing") && not_ready < 2) {
		not_ready++;
		return LIBUSB_ERROR_NOT_FOUND;
	}
	if (!strcmp(scenario, "descriptor-gone")) {
		not_ready++;
		return LIBUSB_ERROR_NO_DEVICE;
	}
	if (!strcmp(scenario, "descriptor-access"))
		return LIBUSB_ERROR_ACCESS;
	if (!strcmp(scenario, "descriptor-invalid"))
		return LIBUSB_ERROR_INVALID_PARAM;
	if (!strcmp(scenario, "missing-endpoint"))
		alternate.bNumEndpoints = 1;
	if (fread_size >= 0 && fread_high_speed)
		endpoints[1].wMaxPacketSize = 512;
	if (config_live)
		lifetime_errors++;
	config_live = 1;
	allocated++;
	*output = &config;
	return 0;
}

void libusb_free_config_descriptor(struct libusb_config_descriptor *config)
{
	if (!config)
		abort();
	if (!config_live)
		lifetime_errors++;
	config_live = 0;
	freed++;
}

int libusb_kernel_driver_active(libusb_device_handle *handle, int interface)
{
	(void)handle;
	(void)interface;
	return 0;
}

int libusb_detach_kernel_driver(libusb_device_handle *handle, int interface)
{
	(void)handle;
	(void)interface;
	abort();
}

int libusb_claim_interface(libusb_device_handle *handle, int interface)
{
	(void)handle;
	(void)interface;
	if (!strcmp(scenario, "claim-gone") && !not_ready) {
		not_ready++;
		return LIBUSB_ERROR_NO_DEVICE;
	}
	if (!strcmp(scenario, "claim-access"))
		return LIBUSB_ERROR_ACCESS;
	return 0;
}

const char *libusb_error_name(int error)
{
	switch (error) {
	case LIBUSB_ERROR_NOT_FOUND:
		return "LIBUSB_ERROR_NOT_FOUND";
	case LIBUSB_ERROR_NO_DEVICE:
		return "LIBUSB_ERROR_NO_DEVICE";
	case LIBUSB_ERROR_ACCESS:
		return "LIBUSB_ERROR_ACCESS";
	case LIBUSB_ERROR_INVALID_PARAM:
		return "LIBUSB_ERROR_INVALID_PARAM";
	default:
		return "unexpected error";
	}
}

int usleep(useconds_t interval)
{
	waited_us += interval;
	return 0;
}

static void check_fread_out(const unsigned char *data, int length)
{
	static int stage;
	static const unsigned char prefix[] = { 1, 2, 3, 4 };
	unsigned int checksum = 0x5a5a + fread_size;
	int combined = !strcmp(fread_shape, "combined");
	int split_zlp = !strcmp(fread_shape, "split-zlp");
	int i, offset;

	if (fread_size >= 4)
		checksum += 0x0201 + 0x0403;
	if (stage == 0) {
		if (length != 1 || data[0] != 3)
			goto bad;
		stage++;
		return;
	}
	if (stage == 1) {
		if (length != (combined ? fread_size + 4 : 4) ||
		    data[0] != (fread_size & 0xff) ||
		    data[1] != (fread_size >> 8) ||
		    data[2] != (checksum & 0xff) || data[3] != (checksum >> 8))
			goto bad;
		if (!combined) {
			stage++;
			if (!fread_size)
				fread_complete = 1;
			return;
		}
		offset = 4;
	} else if (stage == 2 && fread_size) {
		if (length != fread_size)
			goto bad;
		offset = 0;
	} else if (stage == 3 && split_zlp) {
		if (length != 0)
			goto bad;
		fread_complete = 1;
		return;
	} else {
		goto bad;
	}
	for (i = 0; i < fread_size; i++) {
		unsigned char expected = i < 4 ? prefix[i] : 0;

		if (data[offset + i] != expected)
			goto bad;
	}
	stage = 3;
	if (!split_zlp)
		fread_complete = 1;
	return;
bad:
	fprintf(stderr, "unexpected FREAD transfer at stage %d, length %d\n",
		stage, length);
	exit(1);
}

int libusb_bulk_transfer(libusb_device_handle *handle, unsigned char endpoint,
			 unsigned char *data, int length, int *actual,
			 unsigned int timeout)
{
	static const unsigned char incoming[] = {
		0x80, 0x01, 0x52, 0x5c, 'x', 0x8a, 0, 0, 0, 0, 0,    0,	   0, 0,
		0,    0,    0,	  0,	0,   0,	   0, 0, 0, 0, 0,    0,	   0, 0,
		0,    0,    0,	  0,	0,   0,	   0, 0, 0, 0, 0xe4, 0x5a,
	};
	static const unsigned char ack[35] = { [33] = 0xe4, [34] = 0x5a };
	static unsigned char fread_incoming[64];
	static size_t incoming_position, ack_position;
	static int hello_received;

	(void)timeout;
	if (handle != (libusb_device_handle *)&handle_token)
		abort();
	transfers++;
	if (endpoint == 0x81 && hello_received && length > 0) {
		const unsigned char *input = incoming;
		size_t input_size = sizeof(incoming);
		size_t remaining, count;

		if (fread_size >= 0) {
			static const unsigned char open[] = {
				0x81, 0,   7,	0,   0x9f, 0x8a, 'p',
				'a',  'y', 'l', 'o', 'a',  'd',
			};
			unsigned int checksum =
				0x5a5a + 0x0382 + fread_requested;

			memcpy(fread_incoming, incoming, 5);
			memcpy(fread_incoming + 5, open, sizeof(open));
			fread_incoming[18] = 0x82;
			fread_incoming[19] = 3;
			fread_incoming[20] = fread_requested & 0xff;
			fread_incoming[21] = fread_requested >> 8;
			fread_incoming[22] = checksum & 0xff;
			fread_incoming[23] = checksum >> 8;
			memcpy(fread_incoming + 24, incoming + 5,
			       sizeof(incoming) - 5);
			input = fread_incoming;
			input_size = sizeof(incoming) + 19;
		}
		remaining = input_size - incoming_position;
		count = (size_t)length < remaining ? (size_t)length : remaining;

		if (!count)
			abort();
		memcpy(data, input + incoming_position, count);
		incoming_position += count;
		*actual = (int)count;
		return 0;
	}
	if (endpoint == 2) {
		if (!hello_received) {
			if (length != 1 || data[0] != 0)
				abort();
			hello_received = 1;
		} else if (fread_size >= 0 && !fread_complete) {
			check_fread_out(data, length);
		} else {
			if (length <= 0 ||
			    incoming_position !=
				    sizeof(incoming) +
					    (fread_size >= 0 ? 19 : 0) ||
			    (size_t)length > sizeof(ack) - ack_position ||
			    memcmp(data, ack + ack_position, (size_t)length))
				abort();
			ack_position += (size_t)length;
			acknowledged = ack_position == sizeof(ack);
		}
		*actual = length;
		return 0;
	}
	abort();
}
