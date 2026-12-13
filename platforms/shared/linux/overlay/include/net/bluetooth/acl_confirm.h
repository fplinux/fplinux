/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __ACL_CONFIRM_H
#define __ACL_CONFIRM_H

struct acl_confirm {
	u32 cookie;
	bool accepted;
};

/* All operations are serialized by the connection's security_lock. */
static inline void acl_confirm_reset(struct acl_confirm *state)
{
	state->cookie = 0;
	state->accepted = false;
}

static inline void acl_confirm_begin(struct acl_confirm *state, u32 cookie)
{
	state->cookie = cookie;
	state->accepted = false;
}

static inline bool acl_confirm_matches(const struct acl_confirm *state,
				       u32 cookie)
{
	return cookie && cookie == state->cookie;
}

static inline void acl_confirm_complete(struct acl_confirm *state, u32 cookie,
					bool valid)
{
	if (acl_confirm_matches(state, cookie))
		state->accepted = valid;
}

#endif
