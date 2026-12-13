// SPDX-License-Identifier: GPL-2.0-only
#include <net/bluetooth/bluetooth.h>
#include <net/bluetooth/hci_core.h>
#include <net/bluetooth/l2cap.h>
#include <net/bluetooth/rfcomm.h>

u8 rfcomm_security_accepted(struct sock *sk)
{
	struct rfcomm_dlc *d = rfcomm_pi(sk)->dlc;
	struct l2cap_chan *chan;
	struct l2cap_conn *conn;
	u8 accepted = 0;

	rfcomm_security_lock();
	rfcomm_dlc_lock(d);
	lock_sock(sk);
	if (d->owner != sk || d->state != BT_CONNECTED ||
	    sk->sk_state != BT_CONNECTED || !d->session)
		goto unlock;

	chan = l2cap_pi(d->session->sock->sk)->chan;
	l2cap_chan_lock(chan);
	conn = test_bit(FLAG_DEL, &chan->flags) ? NULL : chan->conn;
	if (conn && conn->hcon->type == ACL_LINK)
		accepted = hci_conn_security_accepted(conn->hcon);
	l2cap_chan_unlock(chan);

unlock:
	release_sock(sk);
	rfcomm_dlc_unlock(d);
	rfcomm_security_unlock();
	return accepted;
}
