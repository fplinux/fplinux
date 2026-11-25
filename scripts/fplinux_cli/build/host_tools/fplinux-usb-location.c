/* SPDX-License-Identifier: GPL-2.0-only */
#include <windows.h>
#include <cfgmgr32.h>
#include <initguid.h>
#include <devpkey.h>
#include <stdlib.h>
#include <wchar.h>

#include "fplinux-usb-location.h"

static int device_has_location(libusb_device *device, const wchar_t *location)
{
	/* The Windows libusb backend uses the device's DEVINST as its session ID. */
	DEVINST devnode = libusb_get_session_data(device);
	DEVPROPTYPE type;
	ULONG paths_bytes = 0;
	CONFIGRET status;
	wchar_t *paths;
	const wchar_t *entry, *entry_end, *end;
	int matches = 0;

	status = CM_Get_DevNode_PropertyW(devnode,
					  &DEVPKEY_Device_LocationPaths, &type,
					  NULL, &paths_bytes, 0);
	if (status != CR_BUFFER_SMALL || !paths_bytes)
		return 0;
	paths = malloc(paths_bytes);
	if (!paths)
		return LIBUSB_ERROR_NO_MEM;
	status = CM_Get_DevNode_PropertyW(devnode,
					  &DEVPKEY_Device_LocationPaths, &type,
					  (PBYTE)paths, &paths_bytes, 0);
	if (status == CR_SUCCESS && type == DEVPROP_TYPE_STRING_LIST &&
	    paths_bytes % sizeof(*paths) == 0) {
		end = paths + paths_bytes / sizeof(*paths);
		for (entry = paths; entry < end && *entry;
		     entry = entry_end + 1) {
			entry_end = wmemchr(entry, L'\0', end - entry);
			if (!entry_end)
				break;
			if (CompareStringOrdinal(entry, -1, location, -1,
						 TRUE) == CSTR_EQUAL) {
				matches = 1;
				break;
			}
		}
	}
	free(paths);
	return matches;
}

int fplinux_open_bootrom_usb_location(const char *location,
				      libusb_device_handle **handle)
{
	struct libusb_device_descriptor descriptor;
	libusb_device **devices, *selected = NULL;
	wchar_t *wide_location;
	ssize_t count, i;
	int chars, match, ret;

	*handle = NULL;
	chars = MultiByteToWideChar(CP_ACP, 0, location, -1, NULL, 0);
	if (chars < 2)
		return LIBUSB_ERROR_INVALID_PARAM;
	wide_location = malloc(chars * sizeof(*wide_location));
	if (!wide_location)
		return LIBUSB_ERROR_NO_MEM;
	if (!MultiByteToWideChar(CP_ACP, 0, location, -1, wide_location,
				 chars)) {
		ret = LIBUSB_ERROR_INVALID_PARAM;
		goto free_location;
	}

	count = libusb_get_device_list(NULL, &devices);
	if (count < 0) {
		ret = count;
		goto free_location;
	}
	ret = LIBUSB_ERROR_NOT_FOUND;
	for (i = 0; i < count; i++) {
		if (libusb_get_device_descriptor(devices[i], &descriptor) < 0 ||
		    descriptor.idVendor != 0x1782 ||
		    descriptor.idProduct != 0x4d00)
			continue;
		match = device_has_location(devices[i], wide_location);
		if (match < 0) {
			ret = match;
			goto free_devices;
		}
		if (!match)
			continue;
		if (selected) {
			ret = FPLINUX_USB_LOCATION_AMBIGUOUS;
			goto free_devices;
		}
		selected = devices[i];
	}
	if (selected)
		ret = libusb_open(selected, handle);
free_devices:
	libusb_free_device_list(devices, 1);
free_location:
	free(wide_location);
	return ret;
}
