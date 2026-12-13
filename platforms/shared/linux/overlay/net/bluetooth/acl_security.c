// SPDX-License-Identifier: GPL-2.0-only
/*
 * Live Classic ACL security upgrade state and request.
 *
 * Only BR/EDR ACLs reach this file.  The opt-in owns at most one procedure
 * per hci_conn; baseline callers may wait for that procedure.
 */
#include <net/bluetooth/bluetooth.h>
#include <net/bluetooth/hci_core.h>
#include <net/bluetooth/acl_security.h>

/* One allocator for every ACL security command cookie.  Opt-in procedure
 * commands, READ_ENC_KEY_SIZE and follow-up AUTH share the namespace, so a
 * completion can never be matched against a cookie issued for another
 * command.  Zero is reserved for "no command" and wrap skips it.
 */
static atomic_t acl_sec_cookie_next = ATOMIC_INIT(0);

u32 bt_acl_sec_next_cookie(void)
{
	u32 cookie;

	cookie = (u32)atomic_inc_return(&acl_sec_cookie_next);
	if (!cookie)
		cookie = (u32)atomic_inc_return(&acl_sec_cookie_next);
	return cookie;
}

static void bt_acl_sec_clear_followup(struct bt_acl_sec_state *st)
{
	st->followup_cookie = 0;
	st->followup_pending = false;
}

static void bt_acl_sec_clear_auth_locked(struct bt_acl_sec_state *st)
{
	st->auth_cookie = 0;
	st->auth_instance = 0;
	st->auth_accepted = false;
	st->auth_followup = false;
}

static void bt_acl_sec_clear_deferred(struct bt_acl_sec_state *st)
{
	st->deferred.level = 0;
	st->deferred.auth_type = 0;
	st->deferred.initiator = false;
}

void bt_acl_sec_init(struct bt_acl_sec_state *st)
{
	spin_lock_init(&st->lock);
	st->phase = BT_ACL_SEC_NONE;
	st->gen = 0;
	st->baseline_count = 0;
	st->procedure_gen = 0;
	bt_acl_sec_clear_deferred(st);
	st->delivery_count = 0;
	st->cookie = 0;
	bt_acl_sec_clear_followup(st);
	bt_acl_sec_clear_auth_locked(st);
	st->owned = false;
	st->dispatch = false;
	st->followup_policy = false;
	st->baseline_waiter = false;
	st->read_barrier = false;
	st->error = 0;
}

u32 bt_acl_sec_gen(struct bt_acl_sec_state *st)
{
	unsigned long flags;
	u32 gen;

	spin_lock_irqsave(&st->lock, flags);
	gen = st->gen;
	spin_unlock_irqrestore(&st->lock, flags);

	return gen;
}

bool bt_acl_sec_begin_optin(struct bt_acl_sec_state *st, u32 expected, u32 *gen)
{
	unsigned long flags;
	bool begun = false;

	spin_lock_irqsave(&st->lock, flags);
	if (!st->owned && !st->dispatch && !st->followup_policy &&
	    !st->baseline_count && !st->delivery_count && !st->read_barrier &&
	    st->gen == expected) {
		st->gen = expected + 1;
		st->procedure_gen = st->gen;
		bt_acl_sec_clear_deferred(st);
		bt_acl_sec_clear_followup(st);
		bt_acl_sec_clear_auth_locked(st);
		st->cookie = bt_acl_sec_next_cookie();
		st->phase = BT_ACL_SEC_NONE;
		st->baseline_waiter = false;
		st->error = 0;
		*gen = st->gen;
		begun = true;
	}
	spin_unlock_irqrestore(&st->lock, flags);

	return begun;
}

/* Caller holds st->lock and has verified ownership. */
void bt_acl_sec_defer_locked(struct bt_acl_sec_state *st, u8 level,
			     u8 auth_type, bool initiator)
{
	u8 mitm = (st->deferred.auth_type | auth_type) & 0x01;

	if (level > st->deferred.level) {
		st->deferred.level = level;
		st->deferred.auth_type = auth_type;
	}
	st->deferred.auth_type |= mitm;
	st->deferred.initiator |= initiator;
}

bool bt_acl_sec_take_deferred_locked(struct bt_acl_sec_state *st,
				     u32 procedure_gen,
				     struct bt_acl_sec_deferred *deferred)
{
	if (!st->owned || st->procedure_gen != procedure_gen ||
	    !st->deferred.level)
		return false;

	*deferred = st->deferred;
	bt_acl_sec_clear_deferred(st);
	return true;
}

bool bt_acl_sec_take_deferred(struct bt_acl_sec_state *st, u32 procedure_gen,
			      struct bt_acl_sec_deferred *deferred)
{
	unsigned long flags;
	bool found = false;

	spin_lock_irqsave(&st->lock, flags);
	found = bt_acl_sec_take_deferred_locked(st, procedure_gen, deferred);
	spin_unlock_irqrestore(&st->lock, flags);
	return found;
}

void bt_acl_sec_note_baseline(struct bt_acl_sec_state *st)
{
	unsigned long flags;

	spin_lock_irqsave(&st->lock, flags);
	st->gen++;
	st->baseline_count++;
	spin_unlock_irqrestore(&st->lock, flags);
}

void bt_acl_sec_note_baseline_done(struct bt_acl_sec_state *st)
{
	unsigned long flags;

	spin_lock_irqsave(&st->lock, flags);
	if (st->baseline_count)
		st->baseline_count--;
	spin_unlock_irqrestore(&st->lock, flags);
}

void bt_acl_sec_delivery_done(struct bt_acl_sec_state *st)
{
	unsigned long flags;

	spin_lock_irqsave(&st->lock, flags);
	st->delivery_count--;
	spin_unlock_irqrestore(&st->lock, flags);
}

/* The follow-up AUTH command received its completion event.  Only the
 * matching command identity may drop the follow-up ownership; a completion
 * for another AUTH on the same link must leave it queued.
 */
void bt_acl_sec_followup_complete(struct bt_acl_sec_state *st, u32 cookie)
{
	unsigned long flags;

	spin_lock_irqsave(&st->lock, flags);
	if (cookie && st->followup_pending && st->followup_cookie == cookie)
		bt_acl_sec_clear_followup(st);
	spin_unlock_irqrestore(&st->lock, flags);
}

/* A successful AUTH Command Status accepted the command on the connection.
 * Remember its identity; the later AUTH Complete must not depend on
 * sent_cmd, which another command can own by then.  The actual security
 * level is taken from the connection at the terminal event, so a key
 * update between Status and Complete is not overridden.
 */
void bt_acl_sec_auth_accepted(struct bt_acl_sec_state *st, u32 instance,
			      u32 cookie)
{
	unsigned long flags;

	spin_lock_irqsave(&st->lock, flags);
	st->auth_instance = instance;
	st->auth_cookie = cookie;
	st->auth_followup = cookie && st->followup_pending &&
			    st->followup_cookie == cookie;
	st->auth_accepted = true;
	spin_unlock_irqrestore(&st->lock, flags);
}

/* Consume the accepted AUTH at its terminal event.  A still-queued follow-up
 * has no accepted marker yet and is therefore not mistaken for this event.
 */
bool bt_acl_sec_auth_complete(struct bt_acl_sec_state *st,
			      struct bt_acl_sec_auth_info *info)
{
	unsigned long flags;
	bool found;

	spin_lock_irqsave(&st->lock, flags);
	found = st->auth_accepted;
	if (found) {
		info->cookie = st->auth_cookie;
		info->followup = st->auth_followup;
		bt_acl_sec_clear_auth_locked(st);
	}
	spin_unlock_irqrestore(&st->lock, flags);
	return found;
}

bool bt_acl_sec_auth_expected(struct bt_acl_sec_state *st)
{
	unsigned long flags;
	bool expected;

	spin_lock_irqsave(&st->lock, flags);
	expected = st->auth_accepted || st->owned || st->followup_pending ||
		   st->followup_policy;
	spin_unlock_irqrestore(&st->lock, flags);
	return expected;
}

void bt_acl_sec_auth_clear(struct bt_acl_sec_state *st)
{
	unsigned long flags;

	spin_lock_irqsave(&st->lock, flags);
	bt_acl_sec_clear_auth_locked(st);
	spin_unlock_irqrestore(&st->lock, flags);
}

/* A refused AUTH drops the accepted identity only when it is that command.
 * A refusal for another AUTH on the link must leave the accepted one intact.
 */
void bt_acl_sec_auth_failed(struct bt_acl_sec_state *st, u32 instance,
			    u32 cookie)
{
	unsigned long flags;

	spin_lock_irqsave(&st->lock, flags);
	if (st->auth_accepted && st->auth_instance == instance &&
	    st->auth_cookie == cookie)
		bt_acl_sec_clear_auth_locked(st);
	spin_unlock_irqrestore(&st->lock, flags);
}

void bt_acl_sec_abort(struct bt_acl_sec_state *st, int err)
{
	unsigned long flags;

	spin_lock_irqsave(&st->lock, flags);
	st->phase = BT_ACL_SEC_FAILED;
	st->owned = false;
	st->baseline_waiter = false;
	bt_acl_sec_clear_deferred(st);
	bt_acl_sec_clear_followup(st);
	bt_acl_sec_clear_auth_locked(st);
	if (!st->error)
		st->error = err;
	spin_unlock_irqrestore(&st->lock, flags);
}

static bool bt_acl_sec_fail(struct bt_acl_sec_state *st, u8 phase, u32 cookie,
			    int err, unsigned long *conn_flags, bool *notify)
{
	unsigned long flags;
	bool owned, followup;

	spin_lock_irqsave(&st->lock, flags);
	*notify = false;
	owned = cookie && st->cookie == cookie && st->owned &&
		st->phase == phase;
	/* A follow-up AUTH continues an already dispatched procedure.  It is
	 * bound to its own cookie so a Command Status or driver refusal can
	 * terminate the procedure instead of leaving AUTH_PEND behind.
	 */
	followup = !owned && cookie && st->followup_pending &&
		   st->followup_cookie == cookie && phase == BT_ACL_SEC_AUTH;
	if (owned || followup) {
		*notify = owned ? st->baseline_waiter : true;
		if (*notify)
			st->delivery_count++;
		if (owned)
			st->baseline_waiter = false;
		if (phase == BT_ACL_SEC_AUTH && st->auth_accepted &&
		    st->auth_cookie == cookie)
			bt_acl_sec_clear_auth_locked(st);
		st->phase = BT_ACL_SEC_FAILED;
		st->owned = false;
		bt_acl_sec_clear_deferred(st);
		bt_acl_sec_clear_followup(st);
		if (!st->error)
			st->error = err;
		if (conn_flags) {
			if (phase == BT_ACL_SEC_AUTH)
				clear_bit(HCI_CONN_AUTH_PEND, conn_flags);
			clear_bit(HCI_CONN_ENCRYPT_PEND, conn_flags);
		}
	}
	spin_unlock_irqrestore(&st->lock, flags);

	return owned || followup;
}

bool bt_acl_sec_cmd_failed(struct bt_acl_sec_state *st, u8 phase, u32 cookie,
			   int err, unsigned long *conn_flags, bool *notify)
{
	/* Clear owned/follow-up pending bits before releasing the state lock;
	 * the caller notifies any waiter after the lock is released.
	 */
	return bt_acl_sec_fail(st, phase, cookie, err, conn_flags, notify);
}

bool bt_acl_sec_auth_encrypt(struct hci_conn *conn, int *notify_err)
{
	struct bt_acl_sec_state *st = &conn->acl_sec;
	struct hci_cp_set_conn_encrypt cp;
	unsigned long flags;
	bool owned;
	int err;

	spin_lock_irqsave(&st->lock, flags);
	*notify_err = 0;
	owned = st->owned && (st->phase == BT_ACL_SEC_AUTH ||
			      st->phase == BT_ACL_SEC_ENCRYPT);
	if (owned && test_bit(HCI_CONN_ENCRYPT_PEND, &conn->flags)) {
		st->phase = BT_ACL_SEC_ENCRYPT;
		cp.handle = cpu_to_le16(conn->handle);
		cp.encrypt = 0x01;
		err = hci_send_acl_cmd(conn, HCI_OP_SET_CONN_ENCRYPT,
				       sizeof(cp), &cp);
		if (err) {
			clear_bit(HCI_CONN_ENCRYPT_PEND, &conn->flags);
			if (st->baseline_waiter) {
				*notify_err = err;
				st->delivery_count++;
			}
			st->baseline_waiter = false;
			st->phase = BT_ACL_SEC_FAILED;
			st->owned = false;
			bt_acl_sec_clear_deferred(st);
			if (!st->error)
				st->error = err;
		}
	}
	spin_unlock_irqrestore(&st->lock, flags);
	return owned;
}

bool bt_acl_sec_policy_lock(struct bt_acl_sec_state *st, unsigned long *flags)
{
	spin_lock_irqsave(&st->lock, *flags);
	return st->dispatch || (st->owned && (st->phase == BT_ACL_SEC_AUTH ||
					      st->phase == BT_ACL_SEC_ENCRYPT));
}

void bt_acl_sec_policy_unlock(struct bt_acl_sec_state *st, unsigned long flags)
{
	spin_unlock_irqrestore(&st->lock, flags);
}

void bt_acl_sec_dispatch_end(struct bt_acl_sec_state *st)
{
	unsigned long flags;

	spin_lock_irqsave(&st->lock, flags);
	st->dispatch = false;
	spin_unlock_irqrestore(&st->lock, flags);
}

/* A READ terminal result is applied before its security CFM is delivered.
 * Keep a new opt-in from adopting the procedure while that delivery is in
 * progress, so a stale CFM cannot complete an unrelated procedure.
 */
void bt_acl_sec_read_barrier_begin(struct bt_acl_sec_state *st)
{
	unsigned long flags;

	spin_lock_irqsave(&st->lock, flags);
	st->read_barrier = true;
	spin_unlock_irqrestore(&st->lock, flags);
}

void bt_acl_sec_read_barrier_end(struct bt_acl_sec_state *st)
{
	unsigned long flags;

	spin_lock_irqsave(&st->lock, flags);
	st->read_barrier = false;
	spin_unlock_irqrestore(&st->lock, flags);
}

bool bt_acl_sec_followup_dispatch(struct hci_conn *conn)
{
	struct bt_acl_sec_state *st = &conn->acl_sec;
	unsigned long flags;
	bool dispatch;

	spin_lock_irqsave(&st->lock, flags);
	dispatch = st->followup_policy;
	if (dispatch) {
		st->followup_policy =
			test_bit(HCI_CONN_AUTH_PEND, &conn->flags);
		st->dispatch = true;
	}
	spin_unlock_irqrestore(&st->lock, flags);
	return dispatch;
}

void bt_acl_sec_cfm(struct bt_acl_sec_state *st, u8 status, u8 encrypt,
		    u8 key_size)
{
	unsigned long flags;

	spin_lock_irqsave(&st->lock, flags);
	if (!st->owned)
		goto unlock;

	if (status) {
		st->phase = BT_ACL_SEC_FAILED;
		st->owned = false;
		bt_acl_sec_clear_deferred(st);
		if (!st->error)
			st->error = -EIO;
		goto unlock;
	}

	switch (st->phase) {
	case BT_ACL_SEC_AUTH:
		if (!encrypt) {
			/* Auth done, encryption still pending. */
			st->phase = BT_ACL_SEC_ENCRYPT;
			break;
		}
		if (!key_size) {
			st->phase = BT_ACL_SEC_FAILED;
			st->owned = false;
			bt_acl_sec_clear_deferred(st);
			if (!st->error)
				st->error = -EKEYREJECTED;
			break;
		}
		st->phase = BT_ACL_SEC_DONE;
		st->owned = false;
		break;
	case BT_ACL_SEC_ENCRYPT:
		if (!encrypt) {
			/* Encryption was expected and is off: the procedure
			 * failed even though the event status was zero.
			 */
			st->phase = BT_ACL_SEC_FAILED;
			st->owned = false;
			bt_acl_sec_clear_deferred(st);
			if (!st->error)
				st->error = -EIO;
			break;
		}
		if (!key_size) {
			st->phase = BT_ACL_SEC_FAILED;
			st->owned = false;
			bt_acl_sec_clear_deferred(st);
			if (!st->error)
				st->error = -EKEYREJECTED;
			break;
		}
		st->phase = BT_ACL_SEC_DONE;
		st->owned = false;
		break;
	default:
		break;
	}

unlock:
	if (!st->owned)
		st->baseline_waiter = false;
	spin_unlock_irqrestore(&st->lock, flags);
}

int bt_acl_sec_error(struct bt_acl_sec_state *st)
{
	unsigned long flags;
	int err;

	spin_lock_irqsave(&st->lock, flags);
	err = st->error;
	spin_unlock_irqrestore(&st->lock, flags);

	return err;
}

u8 bt_acl_sec_effective_level(u8 pending, u8 requested)
{
	return pending > requested ? pending : requested;
}

u8 bt_acl_sec_hci_status(int err)
{
	return err == -ENOMEM ? HCI_ERROR_MEMORY_EXCEEDED :
				HCI_ERROR_UNSPECIFIED;
}

int bt_acl_security_upgrade(struct hci_conn *conn)
{
	u32 gen, expected;
	int err;

	if (!conn)
		return -ENOTCONN;

	if (conn->type != ACL_LINK)
		return -EOPNOTSUPP;

	if (conn->state != BT_CONNECTED)
		return -ENOTCONN;

	expected = bt_acl_sec_gen(&conn->acl_sec);

	/* Do not adopt a baseline or higher-level procedure.  In particular a
	 * pending HIGH request must never be rewritten as MEDIUM.
	 */
	if (test_bit(HCI_CONN_AUTH_PEND, &conn->flags) ||
	    test_bit(HCI_CONN_ENCRYPT_PEND, &conn->flags) ||
	    conn->pending_sec_level > BT_SECURITY_MEDIUM)
		return 0;

	/* Snapshot the generation before the pending check; a baseline call
	 * that starts after the check changes the generation and makes the
	 * begin or enqueue fail.  This prevents adopting a shared procedure.
	 */
	if (!bt_acl_sec_begin_optin(&conn->acl_sec, expected, &gen))
		return 0;

	err = hci_conn_security_internal(conn, BT_SECURITY_MEDIUM,
					 HCI_AT_GENERAL_BONDING, true, &gen,
					 NULL);
	return err < 0 ? err : 0;
}
EXPORT_SYMBOL_GPL(bt_acl_security_upgrade);
