// SPDX-License-Identifier: GPL-2.0-only
#include <linux/export.h>
#include <net/bluetooth/bluetooth.h>
#include <net/bluetooth/hci_core.h>

static DEFINE_SPINLOCK(key_size_tracking_lock);

/* The identity of the inflight security READ, captured while the tracking
 * lock is held.  The synthetic abort uses this snapshot instead of the
 * current sent_cmd, which another command may already own.
 */
struct hci_key_size_id {
	u16 handle;
	u32 cookie;
	bool verify_only;
};

static void hci_key_size_aborted(struct hci_dev *hdev,
				 const struct hci_key_size_id *id);

void hci_key_size_cancel_credit(struct hci_dev *hdev)
{
	struct hci_key_size_id id;
	bool terminate;

	spin_lock_bh(&key_size_tracking_lock);
	terminate = READ_ONCE(hdev->security_read_inflight);
	if (terminate) {
		id.handle = hdev->security_read_handle;
		id.cookie = hdev->security_read_cookie;
		id.verify_only = hdev->security_read_verify_only;
		__set_bit(id.handle, hdev->security_ambiguous);
		WRITE_ONCE(hdev->security_read_inflight, false);
		cancel_delayed_work(&hdev->cmd_timer);
	}
	atomic_set(&hdev->cmd_cnt, 1);
	spin_unlock_bh(&key_size_tracking_lock);

	if (terminate)
		hci_key_size_aborted(hdev, &id);
}

bool hci_key_size_started(struct hci_dev *hdev, u16 handle, u32 cookie,
			  bool verify_only)
{
	bool started = false;

	spin_lock_bh(&key_size_tracking_lock);
	handle &= 0x0fff;
	if (!test_bit(handle, hdev->security_ambiguous)) {
		hdev->security_read_handle = handle;
		hdev->security_read_cookie = cookie;
		hdev->security_read_verify_only = verify_only;
		atomic_dec(&hdev->cmd_cnt);
		WRITE_ONCE(hdev->security_read_inflight, true);
		started = true;
	}
	spin_unlock_bh(&key_size_tracking_lock);
	return started;
}

void hci_key_size_send_failed(struct hci_dev *hdev)
{
	struct hci_key_size_id id;
	bool registered;

	spin_lock_bh(&key_size_tracking_lock);
	registered = READ_ONCE(hdev->security_read_inflight);
	if (registered) {
		id.handle = hdev->security_read_handle;
		id.cookie = hdev->security_read_cookie;
		id.verify_only = hdev->security_read_verify_only;
	} else {
		__clear_bit(hdev->security_read_handle,
			    hdev->security_ambiguous);
	}
	WRITE_ONCE(hdev->security_read_inflight, false);
	atomic_set(&hdev->cmd_cnt, 1);
	spin_unlock_bh(&key_size_tracking_lock);

	if (registered)
		hci_key_size_aborted(hdev, &id);
}

void hci_key_size_arm_timer(struct hci_dev *hdev)
{
	spin_lock_bh(&key_size_tracking_lock);
	if (READ_ONCE(hdev->security_read_inflight))
		queue_delayed_work(hdev->workqueue, &hdev->cmd_timer,
				   HCI_CMD_TIMEOUT);
	spin_unlock_bh(&key_size_tracking_lock);
}

enum hci_key_size_event hci_key_size_classify(struct hci_dev *hdev, u16 opcode,
					      struct sk_buff *skb,
					      bool complete)
{
	struct hci_rp_read_enc_key_size *rp;
	enum hci_key_size_event event = HCI_KEY_SIZE_EVENT_NORMAL;
	u16 handle;

	spin_lock_bh(&key_size_tracking_lock);
	if (complete && opcode == HCI_OP_READ_ENC_KEY_SIZE &&
	    skb->len >= sizeof(*rp)) {
		rp = (void *)skb->data;
		handle = le16_to_cpu(rp->handle);
		if (handle < 4096 &&
		    test_bit(handle, hdev->security_ambiguous)) {
			__clear_bit(handle, hdev->security_ambiguous);
			event = HCI_KEY_SIZE_EVENT_STALE_READ;
			goto unlock;
		}
	}
	if (!READ_ONCE(hdev->security_read_inflight))
		goto unlock;
	if (opcode != HCI_OP_READ_ENC_KEY_SIZE) {
		/* The inflight READ owns the single command credit and the
		 * command timer.  A foreign completion is a late response to
		 * a command that was already retired from the host state.
		 */
		event = HCI_KEY_SIZE_EVENT_FOREIGN;
		goto unlock;
	}
	if (complete) {
		if (skb->len < sizeof(*rp)) {
			event = HCI_KEY_SIZE_EVENT_STALE_READ;
			goto unlock;
		}
		rp = (void *)skb->data;
		if (le16_to_cpu(rp->handle) != hdev->security_read_handle) {
			event = HCI_KEY_SIZE_EVENT_STALE_READ;
			goto unlock;
		}
		/* Claim the response before cancellation can record it as lost. */
		WRITE_ONCE(hdev->security_read_inflight, false);
	}
unlock:
	spin_unlock_bh(&key_size_tracking_lock);
	return event;
}

bool hci_key_size_status(struct hci_dev *hdev, u8 status)
{
	struct hci_rp_read_enc_key_size rp = { .status = status };
	bool inflight, expired;

	spin_lock_bh(&key_size_tracking_lock);
	inflight = READ_ONCE(hdev->security_read_inflight);
	/* Command Status carries no handle. */
	expired = !bitmap_empty(hdev->security_ambiguous, 4096);
	rp.handle = cpu_to_le16(hdev->security_read_handle);
	if (inflight && !expired && status)
		WRITE_ONCE(hdev->security_read_inflight, false);
	spin_unlock_bh(&key_size_tracking_lock);
	if (expired)
		return true;
	if (!inflight)
		return false;
	if (!status)
		return true;
	hci_key_size_complete(hdev, &rp);
	return false;
}

bool hci_key_size_ambiguous(struct hci_dev *hdev, u16 handle)
{
	bool lost;

	spin_lock_bh(&key_size_tracking_lock);
	lost = test_bit(handle & 0x0fff, hdev->security_ambiguous);
	spin_unlock_bh(&key_size_tracking_lock);
	return lost;
}
EXPORT_SYMBOL_GPL(hci_key_size_ambiguous);

bool hci_key_size_finished(struct hci_dev *hdev, u16 handle)
{
	bool lost;

	spin_lock_bh(&key_size_tracking_lock);
	lost = test_bit(handle & 0x0fff, hdev->security_ambiguous);
	WRITE_ONCE(hdev->security_read_inflight, false);
	spin_unlock_bh(&key_size_tracking_lock);
	return lost;
}

void hci_key_size_reset(struct hci_dev *hdev)
{
	spin_lock_bh(&key_size_tracking_lock);
	WRITE_ONCE(hdev->security_read_inflight, false);
	hdev->security_read_cookie = 0;
	hdev->security_read_verify_only = false;
	bitmap_zero(hdev->security_ambiguous, 4096);
	spin_unlock_bh(&key_size_tracking_lock);
}

static void hci_key_size_notify(struct hci_conn *conn, u8 status, u64 epoch)
{
	bool owned = conn->type == ACL_LINK && epoch;

	if (owned)
		hci_conn_get(conn);
	if (status && conn->type == ACL_LINK && conn->state == BT_CONNECTED) {
		hci_conn_get(conn);
		conn->security_read_reject_epoch = epoch;
		conn->security_read_reject_active = true;
		hci_encrypt_cfm_read(conn, status);
		conn->security_read_reject_active = false;
		conn->security_read_reject_epoch = 0;
		hci_conn_put(conn);
	} else {
		hci_encrypt_cfm_read(conn, status);
	}
	if (owned) {
		spin_lock_bh(&conn->security_lock);
		if (conn->security_read_epoch == epoch)
			conn->security_read_epoch = 0;
		spin_unlock_bh(&conn->security_lock);
		hci_conn_put(conn);
	}
}

static u8 hci_key_size_result(struct hci_dev *hdev, void *data, bool rejected,
			      const struct hci_key_size_id *abort_id)
{
	struct hci_rp_read_enc_key_size abort_rp;
	struct hci_rp_read_enc_key_size *rp = data;
	struct hci_cp_read_enc_key_size *sent;
	struct hci_conn *conn;
	u8 *key_enc_size;
	u32 cookie;
	u64 wait_epoch = 0;
	u16 handle;
	u8 status;
	bool verify_only, confirm_current, normal_current, lost;
	bool barrier = false;
	bool synthetic = abort_id != NULL;

	hci_dev_lock(hdev);

	if (synthetic) {
		/* The credit has already been returned.  Use only the identity
		 * captured with the inflight READ; sent_cmd may now belong to
		 * a different command.
		 */
		handle = abort_id->handle;
		cookie = abort_id->cookie;
		verify_only = abort_id->verify_only;
		abort_rp.status = HCI_ERROR_AUTH_FAILURE;
		abort_rp.handle = cpu_to_le16(handle);
		abort_rp.key_size = 0;
		rp = &abort_rp;
		rejected = true;
		status = rp->status;
	} else {
		if (!rp || !hdev->sent_cmd ||
		    hci_skb_opcode(hdev->sent_cmd) !=
			    HCI_OP_READ_ENC_KEY_SIZE ||
		    hdev->sent_cmd->len <
			    HCI_COMMAND_HDR_SIZE + sizeof(*sent)) {
			status = 0xff;
			goto done;
		}

		sent = (void *)(hdev->sent_cmd->data + HCI_COMMAND_HDR_SIZE);
		cookie = bt_cb(hdev->sent_cmd)->hci.security_cookie;
		verify_only = bt_cb(hdev->sent_cmd)->hci.security_verify_only;
		handle = le16_to_cpu(rp->handle);
		status = rp->status;
		if (le16_to_cpu(sent->handle) != handle) {
			status = 0xff;
			goto done;
		}
	}

	/* An ordinary READ has no security cookie.  It may own the tracking
	 * slot, but it must not change the ACL security state.
	 */
	if (!cookie) {
		if (!synthetic)
			hci_key_size_finished(hdev, handle);
		status = synthetic ? 0xff : status;
		goto done;
	}

	if (synthetic)
		lost = true;
	else
		lost = rejected || hci_key_size_finished(hdev, handle);

	conn = hci_conn_hash_lookup_handle(hdev, handle);
	if (!conn) {
		status = 0xff;
		goto done;
	}

	spin_lock_bh(&conn->security_lock);
	confirm_current = acl_confirm_matches(&conn->security_confirm, cookie);
	normal_current = cookie && cookie == conn->security_normal_cookie;
	if (!verify_only && normal_current) {
		wait_epoch = conn->security_normal_epoch;
		conn->security_normal_cookie = 0;
		conn->security_normal_epoch = 0;
	}
	spin_unlock_bh(&conn->security_lock);

	/* A synthetic abort must still have its own registered security READ.
	 * A new READ may have replaced the registration in the meantime.
	 */
	if ((verify_only && !confirm_current) ||
	    (!verify_only && !normal_current)) {
		status = 0xff;
		goto done;
	}

	if (lost) {
		status = HCI_ERROR_AUTH_FAILURE;
		if (!verify_only) {
			if (rejected) {
				spin_lock_bh(&conn->security_lock);
				conn->enc_key_size = 0;
				if (wait_epoch &&
				    conn->security_read_epoch == wait_epoch)
					conn->security_read_status = status;
				bt_acl_sec_read_barrier_begin(&conn->acl_sec);
				barrier = true;
				spin_unlock_bh(&conn->security_lock);
			}
			hci_key_size_notify(conn, status, wait_epoch);
			if (barrier)
				bt_acl_sec_read_barrier_end(&conn->acl_sec);
		}
		goto done;
	}

	key_enc_size = hci_conn_key_enc_size(conn);
	if (!status && (rp->key_size < hdev->min_enc_key_size ||
			(key_enc_size && rp->key_size < *key_enc_size)))
		status = HCI_ERROR_AUTH_FAILURE;

	if (!verify_only) {
		spin_lock_bh(&conn->security_lock);
		conn->enc_key_size = rp->status ? 0 : rp->key_size;
		if (status && wait_epoch &&
		    conn->security_read_epoch == wait_epoch)
			conn->security_read_status = status;
		/* The terminal result is applied before its CFM is
		 * delivered.  Hold a new opt-in off until delivery
		 * completes, so this CFM cannot finish another
		 * procedure.
		 */
		bt_acl_sec_read_barrier_begin(&conn->acl_sec);
		barrier = true;
		if (!rp->status && status) {
			clear_bit(HCI_CONN_ENCRYPT, &conn->flags);
			clear_bit(HCI_CONN_AES_CCM, &conn->flags);
		}
		if (!rp->status && key_enc_size &&
		    *key_enc_size != conn->enc_key_size)
			*key_enc_size = conn->enc_key_size;
		spin_unlock_bh(&conn->security_lock);
	}

	spin_lock_bh(&conn->security_lock);
	acl_confirm_complete(&conn->security_confirm, cookie,
			     !status && !hci_key_size_ambiguous(hdev, handle) &&
				     conn->type == ACL_LINK &&
				     test_bit(HCI_CONN_ENCRYPT, &conn->flags));
	spin_unlock_bh(&conn->security_lock);

	if (!verify_only)
		hci_key_size_notify(conn, status, wait_epoch);
	if (barrier)
		bt_acl_sec_read_barrier_end(&conn->acl_sec);
done:
	hci_dev_unlock(hdev);
	return status;
}

static void hci_key_size_aborted(struct hci_dev *hdev,
				 const struct hci_key_size_id *id)
{
	hci_key_size_result(hdev, NULL, true, id);
}

u8 hci_key_size_complete(struct hci_dev *hdev, void *data)
{
	return hci_key_size_result(hdev, data, false, NULL);
}

void hci_key_size_rejected(struct hci_dev *hdev, u16 handle)
{
	struct hci_rp_read_enc_key_size rp = {
		.status = HCI_ERROR_AUTH_FAILURE,
		.handle = cpu_to_le16(handle),
	};

	hci_key_size_result(hdev, &rp, true, NULL);
}
