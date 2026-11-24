/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <xkbcommon/xkbcommon.h>

static xkb_keycode_t keycode(struct xkb_keymap *keymap, const char *name)
{
	xkb_keycode_t code = xkb_keymap_key_by_name(keymap, name);

	assert(code != XKB_KEYCODE_INVALID);
	return code;
}

static void test_keymap(struct xkb_keymap *keymap)
{
	struct xkb_state *state = xkb_state_new(keymap);

	assert(state);
	assert(xkb_keymap_num_layouts(keymap) == 1);
	assert(xkb_state_key_get_one_sym(state, keycode(keymap, "FK13")) ==
	       XKB_KEY_F13);
	xkb_state_unref(state);
}

int main(int argc, char **argv)
{
	const struct xkb_rule_names names = {
		.rules = "fplinux",
		.model = "pc105",
		.layout = "us",
		.variant = "",
		.options = "",
	};
	struct xkb_context *context;
	struct xkb_keymap *keymap;

	assert(argc == 2);
	context = xkb_context_new(XKB_CONTEXT_NO_DEFAULT_INCLUDES |
				  XKB_CONTEXT_NO_ENVIRONMENT_NAMES);
	assert(context);
	assert(xkb_context_include_path_append(context, argv[1]));
	keymap = xkb_keymap_new_from_names(context, &names,
					   XKB_KEYMAP_COMPILE_NO_FLAGS);
	assert(keymap);
	test_keymap(keymap);
	xkb_keymap_unref(keymap);
	xkb_context_unref(context);
	return 0;
}
