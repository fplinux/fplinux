/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SECURITY_WAIT_EPOCH_H
#define SECURITY_WAIT_EPOCH_H

/* The caller must finish the Classic security decision before unlocking. */
static inline u64 security_wait_epoch_lock(struct hci_conn *conn)
{
	spin_lock_bh(&conn->security_lock);
	return conn->security_wait_epoch;
}

static inline void security_wait_epoch_unlock(struct hci_conn *conn)
{
	spin_unlock_bh(&conn->security_lock);
}

static inline u64 security_wait_epoch_next(struct hci_conn *conn)
{
	if (!++conn->security_wait_epoch)
		++conn->security_wait_epoch;
	return conn->security_wait_epoch;
}

/* Called under security_lock while publishing the encryption state. */
static inline u64 security_wait_epoch_encrypt_change(struct hci_conn *conn,
						     bool read)
{
	u64 epoch = 0;

	/* A READ issued for the previous encryption state does not belong to
	 * the procedure this change starts (or to the state after it).  Drop
	 * its identity so a stale completion/timeout cannot be matched to a
	 * later owner.
	 */
	conn->security_normal_cookie = 0;
	conn->security_normal_epoch = 0;

	if (test_bit(HCI_CONN_ENCRYPT_PEND, &conn->flags)) {
		epoch = conn->security_wait_epoch;
		security_wait_epoch_next(conn);
	} else if (read) {
		/* Leave the prior epoch to any unrelated AUTH waiters. */
		epoch = security_wait_epoch_next(conn);
		security_wait_epoch_next(conn);
	}
	conn->security_read_epoch = read ? epoch : 0;
	conn->security_read_status = 0;
	clear_bit(HCI_CONN_ENCRYPT_PEND, &conn->flags);
	return read ? epoch : 0;
}

#endif
