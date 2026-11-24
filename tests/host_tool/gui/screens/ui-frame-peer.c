/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "ui-frame-peer.h"
#include "xdg-shell-server-protocol.h"

#include <assert.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon.h>

uint64_t fplinux_ui_frame_now_ms(void)
{
	struct timespec now;

	assert(clock_gettime(CLOCK_MONOTONIC, &now) == 0);
	return (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void destroy_resource(struct wl_client *client,
			     struct wl_resource *resource)
{
	(void)client;
	wl_resource_destroy(resource);
}

static void attach_buffer(struct wl_client *client, struct wl_resource *surface,
			  struct wl_resource *buffer, int32_t x, int32_t y)
{
	struct fplinux_ui_frame_peer *compositor =
		wl_resource_get_user_data(surface);

	(void)client;
	assert(x == 0 && y == 0);
	compositor->pending = buffer;
}

static void damage_surface(struct wl_client *client,
			   struct wl_resource *surface, int32_t x, int32_t y,
			   int32_t width, int32_t height)
{
	struct fplinux_ui_frame_peer *compositor =
		wl_resource_get_user_data(surface);
	struct fplinux_ui_frame_rect *damage = &compositor->pending_damage;
	int right, bottom;

	(void)client;
	/* UI clients damage only nonempty rectangles of their surface. */
	assert(x >= 0 && y >= 0 && width > 0 && height > 0);
	assert(width <= INT_MAX - x && height <= INT_MAX - y);
	if (!damage->width) {
		*damage = (struct fplinux_ui_frame_rect){ x, y, width, height };
		return;
	}
	right = damage->x + damage->width;
	bottom = damage->y + damage->height;
	if (x + width > right)
		right = x + width;
	if (y + height > bottom)
		bottom = y + height;
	if (x < damage->x)
		damage->x = x;
	if (y < damage->y)
		damage->y = y;
	damage->width = right - damage->x;
	damage->height = bottom - damage->y;
}

/* Row y of an SHM buffer in RGB565: XRGB8888 keeps each channel's top bits. */
static void read_row(const struct fplinux_ui_frame_peer *compositor,
		     const unsigned char *data, int stride, int y,
		     uint16_t *row)
{
	const unsigned char *line = data + (size_t)y * stride;

	if (compositor->format == WL_SHM_FORMAT_RGB565) {
		memcpy(row, line, (size_t)compositor->width * sizeof(*row));
		return;
	}
	for (int x = 0; x < compositor->width; ++x) {
		uint32_t pixel;

		memcpy(&pixel, line + (size_t)x * sizeof(pixel), sizeof(pixel));
		row[x] = (uint16_t)(((pixel >> 8) & 0xf800) |
				    ((pixel >> 5) & 0x07e0) |
				    ((pixel >> 3) & 0x001f));
	}
}

static void configure_surface(struct fplinux_ui_frame_peer *peer,
			      uint32_t state)
{
	struct wl_array states;

	assert(peer->shell && peer->toplevel && !peer->configure_pending);
	wl_array_init(&states);
	if (state) {
		uint32_t *entry = wl_array_add(&states, sizeof(*entry));

		assert(entry);
		*entry = state;
	}
	peer->configure_serial = wl_display_next_serial(peer->display);
	peer->configure_pending = true;
	peer->configure_acked = false;
	xdg_toplevel_send_configure(peer->toplevel, peer->configure_width,
				    peer->configure_height, &states);
	xdg_surface_send_configure(peer->shell, peer->configure_serial);
	wl_array_release(&states);
	peer->configured = true;
}

void fplinux_ui_frame_configure(struct fplinux_ui_frame_peer *peer, int width,
				int height, bool fullscreen)
{
	assert(peer->configured && !peer->configure_pending);
	assert(width > 0 && width <= INT_MAX / (int)sizeof(uint16_t));
	assert(height > 0);
	assert((size_t)width <= SIZE_MAX / sizeof(uint16_t) / (size_t)height);
	peer->configure_width = width;
	peer->configure_height = height;
	configure_surface(peer, fullscreen ? XDG_TOPLEVEL_STATE_FULLSCREEN :
					     XDG_TOPLEVEL_STATE_MAXIMIZED);
}

static void commit_surface(struct wl_client *client,
			   struct wl_resource *surface)
{
	struct fplinux_ui_frame_peer *compositor =
		wl_resource_get_user_data(surface);
	struct fplinux_ui_frame_rect damage = compositor->pending_damage;
	int pixel_bytes = compositor->format == WL_SHM_FORMAT_RGB565 ? 2 : 4;
	struct wl_shm_buffer *buffer;
	const unsigned char *data;
	uint16_t *row;
	int width, height, stride;

	(void)client;
	if (!compositor->configured) {
		configure_surface(compositor, 0);
		return;
	}
	/* Initial mapping needs ACK; later commits can still use the old size. */
	assert(compositor->commits || compositor->configure_acked);
	width = compositor->configure_acked ? compositor->configure_width :
					      compositor->width;
	height = compositor->configure_acked ? compositor->configure_height :
					       compositor->height;
	assert(compositor->pending);
	buffer = wl_shm_buffer_get(compositor->pending);
	assert(buffer);
	assert(wl_shm_buffer_get_format(buffer) == compositor->format);
	assert(wl_shm_buffer_get_width(buffer) == width);
	assert(wl_shm_buffer_get_height(buffer) == height);
	stride = wl_shm_buffer_get_stride(buffer);
	assert(stride % pixel_bytes == 0 && stride / pixel_bytes >= width);
	/* Each UI commit presents a changed frame within its buffer. */
	assert(damage.width && damage.x + damage.width <= width &&
	       damage.y + damage.height <= height);
	/* No previous image of this size can supply undamaged pixels. */
	if (!compositor->commits || width != compositor->width ||
	    height != compositor->height)
		assert(damage.x == 0 && damage.y == 0 &&
		       damage.width == width && damage.height == height);
	if (width != compositor->width || height != compositor->height) {
		uint16_t *snapshot =
			malloc((size_t)width * height * sizeof(*snapshot));

		assert(snapshot);
		free(compositor->pixels);
		compositor->pixels = snapshot;
		compositor->width = width;
		compositor->height = height;
	}
	row = malloc((size_t)width * sizeof(*row));
	assert(row);
	wl_shm_buffer_begin_access(buffer);
	data = wl_shm_buffer_get_data(buffer);
	for (int y = 0; y < height; ++y) {
		uint16_t *image = compositor->pixels + (size_t)y * width;

		read_row(compositor, data, stride, y, row);
		if (y >= damage.y && y < damage.y + damage.height)
			memcpy(image + damage.x, row + damage.x,
			       (size_t)damage.width * sizeof(*row));
		/* Outside its damage, a buffer still holds the previous frame. */
		assert(!memcmp(image, row, (size_t)width * sizeof(*row)));
	}
	wl_shm_buffer_end_access(buffer);
	free(row);
	compositor->damage = damage;
	compositor->pending_damage = (struct fplinux_ui_frame_rect){ 0 };
	if (compositor->configure_acked) {
		compositor->configure_pending = false;
		compositor->configure_acked = false;
	}
	if (compositor->release_frames)
		wl_buffer_send_release(compositor->pending);
	else if (!compositor->held[0])
		compositor->held[0] = compositor->pending;
	else {
		assert(!compositor->held[1]);
		compositor->held[1] = compositor->pending;
	}
	compositor->pending = NULL;
	++compositor->commits;
}

static const struct wl_surface_interface surface_interface = {
	.destroy = destroy_resource,
	.attach = attach_buffer,
	.damage = damage_surface,
	.commit = commit_surface,
};

static void create_surface(struct wl_client *client,
			   struct wl_resource *resource, uint32_t id)
{
	struct fplinux_ui_frame_peer *compositor =
		wl_resource_get_user_data(resource);

	assert(!compositor->surface);
	compositor->surface =
		wl_resource_create(client, &wl_surface_interface,
				   wl_resource_get_version(resource), id);
	assert(compositor->surface);
	wl_resource_set_implementation(compositor->surface, &surface_interface,
				       compositor, NULL);
}

static const struct wl_compositor_interface compositor_interface = {
	.create_surface = create_surface,
};

static void bind_compositor(struct wl_client *client, void *data,
			    uint32_t version, uint32_t id)
{
	struct wl_resource *resource = wl_resource_create(
		client, &wl_compositor_interface, version, id);

	assert(resource);
	wl_resource_set_implementation(resource, &compositor_interface, data,
				       NULL);
}

static void set_text(struct wl_client *client, struct wl_resource *resource,
		     const char *text)
{
	(void)client;
	(void)resource;
	(void)text;
}

static const struct xdg_toplevel_interface toplevel_interface = {
	.destroy = destroy_resource,
	.set_title = set_text,
	.set_app_id = set_text,
};

static void get_toplevel(struct wl_client *client, struct wl_resource *resource,
			 uint32_t id)
{
	struct fplinux_ui_frame_peer *compositor =
		wl_resource_get_user_data(resource);

	compositor->toplevel =
		wl_resource_create(client, &xdg_toplevel_interface, 1, id);
	assert(compositor->toplevel);
	wl_resource_set_implementation(compositor->toplevel,
				       &toplevel_interface, compositor, NULL);
}

static void ack_configure(struct wl_client *client,
			  struct wl_resource *resource, uint32_t serial)
{
	struct fplinux_ui_frame_peer *peer =
		wl_resource_get_user_data(resource);

	(void)client;
	assert(peer->configure_pending && !peer->configure_acked &&
	       serial == peer->configure_serial);
	peer->configure_acked = true;
}

static const struct xdg_surface_interface shell_surface_interface = {
	.destroy = destroy_resource,
	.get_toplevel = get_toplevel,
	.ack_configure = ack_configure,
};

static void get_shell_surface(struct wl_client *client,
			      struct wl_resource *resource, uint32_t id,
			      struct wl_resource *surface)
{
	struct fplinux_ui_frame_peer *compositor =
		wl_resource_get_user_data(resource);

	assert(surface == compositor->surface);
	compositor->shell =
		wl_resource_create(client, &xdg_surface_interface, 1, id);
	assert(compositor->shell);
	wl_resource_set_implementation(
		compositor->shell, &shell_surface_interface, compositor, NULL);
}

static const struct xdg_wm_base_interface shell_interface = {
	.destroy = destroy_resource,
	.get_xdg_surface = get_shell_surface,
};

static void bind_shell(struct wl_client *client, void *data, uint32_t version,
		       uint32_t id)
{
	struct wl_resource *resource =
		wl_resource_create(client, &xdg_wm_base_interface, version, id);

	assert(resource);
	wl_resource_set_implementation(resource, &shell_interface, data, NULL);
}

void fplinux_ui_frame_send_keymap(struct fplinux_ui_frame_keyboard *peer)
{
	struct xkb_context *context =
		xkb_context_new(XKB_CONTEXT_NO_DEFAULT_INCLUDES |
				XKB_CONTEXT_NO_ENVIRONMENT_NAMES);
	FILE *source = fopen(peer->compositor->keymap_path, "r");
	struct xkb_keymap *keymap;
	char *text;
	size_t bytes;
	int fd;

	assert(context && source);
	keymap = xkb_keymap_new_from_file(context, source,
					  XKB_KEYMAP_FORMAT_TEXT_V1, 0);
	assert(fclose(source) == 0);
	assert(keymap);
	text = xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
	assert(text);
	bytes = strlen(text) + 1;
	assert(bytes <= UINT32_MAX);
	fd = memfd_create("ui-frame-keymap", MFD_CLOEXEC);
	assert(fd >= 0);
	assert(write(fd, text, bytes) == (ssize_t)bytes);
	wl_keyboard_send_keymap(peer->keyboard,
				WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd,
				(uint32_t)bytes);
	assert(close(fd) == 0);
	free(text);
	xkb_keymap_unref(keymap);
	xkb_context_unref(context);
}

static const struct wl_keyboard_interface keyboard_interface = {
	.release = destroy_resource,
};

static void keyboard_destroyed(struct wl_resource *resource)
{
	struct fplinux_ui_frame_keyboard *peer =
		wl_resource_get_user_data(resource);

	peer->keyboard = NULL;
}

static void get_keyboard(struct wl_client *client, struct wl_resource *resource,
			 uint32_t id)
{
	struct fplinux_ui_frame_keyboard *peer =
		wl_resource_get_user_data(resource);

	assert(!peer->keyboard);
	++peer->keyboard_requests;
	peer->keyboard = wl_resource_create(client, &wl_keyboard_interface,
					    wl_resource_get_version(resource),
					    id);
	assert(peer->keyboard);
	wl_resource_set_implementation(peer->keyboard, &keyboard_interface,
				       peer, keyboard_destroyed);
	fplinux_ui_frame_send_keymap(peer);
	wl_keyboard_send_repeat_info(peer->keyboard, 20, 80);
}

static const struct wl_seat_interface seat_interface = {
	.get_keyboard = get_keyboard,
	.release = destroy_resource,
};

static void bind_seat(struct wl_client *client, void *data, uint32_t version,
		      uint32_t id)
{
	struct fplinux_ui_frame_keyboard *peer = data;

	assert(!peer->seat);
	peer->seat =
		wl_resource_create(client, &wl_seat_interface, version, id);
	assert(peer->seat);
	wl_resource_set_implementation(peer->seat, &seat_interface, peer, NULL);
	wl_seat_send_capabilities(peer->seat, WL_SEAT_CAPABILITY_KEYBOARD);
	wl_seat_send_name(peer->seat, peer->name);
}

static void add_keyboards(struct fplinux_ui_frame_peer *compositor)
{
	const char *names[] = { "external-keyboard", FPLINUX_UI_KEYPAD_SEAT };

	for (unsigned int i = 0; i < 2; ++i) {
		struct fplinux_ui_frame_keyboard *peer =
			&compositor->keyboards[i];

		peer->compositor = compositor;
		peer->name = names[i];
		peer->global = wl_global_create(compositor->display,
						&wl_seat_interface, 5, peer,
						bind_seat);
		assert(peer->global);
	}
}

void fplinux_ui_frame_focus_keyboard(struct fplinux_ui_frame_keyboard *peer)
{
	struct wl_array keys;

	wl_array_init(&keys);
	wl_keyboard_send_enter(
		peer->keyboard,
		wl_display_next_serial(peer->compositor->display),
		peer->compositor->surface, &keys);
	wl_array_release(&keys);
	wl_keyboard_send_modifiers(peer->keyboard, 1, 0, 0, 0, 0);
	wl_display_flush_clients(peer->compositor->display);
}

void fplinux_ui_frame_send_key(struct fplinux_ui_frame_keyboard *peer,
			       unsigned int code, bool pressed)
{
	wl_keyboard_send_key(peer->keyboard,
			     wl_display_next_serial(peer->compositor->display),
			     0xf1234567, code,
			     pressed ? WL_KEYBOARD_KEY_STATE_PRESSED :
				       WL_KEYBOARD_KEY_STATE_RELEASED);
	wl_display_flush_clients(peer->compositor->display);
}

void fplinux_ui_frame_release_buffers(struct fplinux_ui_frame_peer *compositor)
{
	for (unsigned int i = 0; i < 2; ++i)
		if (compositor->held[i]) {
			wl_buffer_send_release(compositor->held[i]);
			compositor->held[i] = NULL;
		}
	wl_display_flush_clients(compositor->display);
}

int fplinux_ui_frame_listen_session(const char *path)
{
	struct sockaddr_un address = { .sun_family = AF_UNIX };
	int listener = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);

	assert(listener >= 0);
	assert(strlen(path) < sizeof(address.sun_path));
	strcpy(address.sun_path, path);
	assert(bind(listener, (struct sockaddr *)&address, sizeof(address)) ==
	       0);
	assert(listen(listener, 1) == 0);
	return listener;
}

void fplinux_ui_frame_socketpair(int sockets[2])
{
	assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0);
}

void fplinux_ui_frame_client_environment(int socket, const char *session_path)
{
	char descriptor[32];

	snprintf(descriptor, sizeof(descriptor), "%d", socket);
	assert(setenv("WAYLAND_SOCKET", descriptor, 1) == 0);
	assert(setenv("FPLINUX_UI_SESSION_SOCKET", session_path, 1) == 0);
}

static void init_peer(struct fplinux_ui_frame_peer *peer, int socket, int width,
		      int height, const char *keymap_path, uint32_t format)
{
	assert(width > 0 && width <= INT_MAX / (int)sizeof(uint16_t));
	assert(height > 0);
	assert((size_t)width <= SIZE_MAX / sizeof(uint16_t) / (size_t)height);
	*peer = (struct fplinux_ui_frame_peer){
		.format = format,
		.width = width,
		.height = height,
		.configure_width = width,
		.configure_height = height,
		.release_frames = true,
		.keymap_path = keymap_path,
	};
	peer->pixels = malloc((size_t)width * height * sizeof(uint16_t));
	assert(peer->pixels);
	peer->display = wl_display_create();
	assert(peer->display);
	peer->loop = wl_display_get_event_loop(peer->display);
	/* libwayland always offers ARGB8888 and XRGB8888. */
	assert(wl_display_init_shm(peer->display) == 0);
	if (format == WL_SHM_FORMAT_RGB565)
		assert(wl_display_add_shm_format(peer->display,
						 WL_SHM_FORMAT_RGB565));
	assert(wl_global_create(peer->display, &wl_compositor_interface, 4,
				peer, bind_compositor));
	assert(wl_global_create(peer->display, &xdg_wm_base_interface, 1, peer,
				bind_shell));
	if (keymap_path)
		add_keyboards(peer);
	assert(wl_client_create(peer->display, socket));
}

void fplinux_ui_frame_init(struct fplinux_ui_frame_peer *peer, int socket,
			   int width, int height, const char *keymap_path)
{
	init_peer(peer, socket, width, height, keymap_path,
		  WL_SHM_FORMAT_RGB565);
}

void fplinux_ui_frame_init_xrgb8888(struct fplinux_ui_frame_peer *peer,
				    int socket, int width, int height,
				    const char *keymap_path)
{
	init_peer(peer, socket, width, height, keymap_path,
		  WL_SHM_FORMAT_XRGB8888);
}

void fplinux_ui_frame_cleanup(struct fplinux_ui_frame_peer *peer)
{
	wl_display_destroy_clients(peer->display);
	wl_display_destroy(peer->display);
	free(peer->pixels);
}

void fplinux_ui_frame_pump(struct fplinux_ui_frame_peer *peer)
{
	assert(wl_event_loop_dispatch(peer->loop, 5) >= 0);
	wl_display_flush_clients(peer->display);
}

void fplinux_ui_frame_wait_readable(struct fplinux_ui_frame_peer *peer, int fd)
{
	struct pollfd descriptor = { .fd = fd, .events = POLLIN };
	uint64_t deadline = fplinux_ui_frame_now_ms() + 3000;
	int ready;

	do {
		fplinux_ui_frame_pump(peer);
		ready = poll(&descriptor, 1, 0);
		assert(ready >= 0);
	} while (!ready && fplinux_ui_frame_now_ms() < deadline);
	assert(ready == 1 && (descriptor.revents & POLLIN));
}

int fplinux_ui_frame_accept_session(struct fplinux_ui_frame_peer *peer,
				    int listener)
{
	int session;

	fplinux_ui_frame_wait_readable(peer, listener);
	session = accept4(listener, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
	assert(session >= 0);
	return session;
}

struct fplinux_ui_session_message
fplinux_ui_frame_wait_message(struct fplinux_ui_frame_peer *peer, int session)
{
	uint64_t deadline = fplinux_ui_frame_now_ms() + 3000;
	struct fplinux_ui_session_message message;
	int received;

	do {
		fplinux_ui_frame_pump(peer);
		received = fplinux_ui_session_receive(session, &message);
		assert(received >= 0);
	} while (!received && fplinux_ui_frame_now_ms() < deadline);
	assert(received == 1);
	return message;
}
