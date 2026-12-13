/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef L2CAP_SECURITY_WAIT_H
#define L2CAP_SECURITY_WAIT_H

/* Call with the channel locked. */
static inline bool l2cap_security_wait_matches(struct l2cap_chan *chan,
					       u64 epoch)
{
	return epoch && chan->classic_wait_epoch == epoch &&
	       chan->state == BT_CONNECTED && chan->ops->security_rejected;
}

#endif
