// SPDX-License-Identifier: GPL-2.0-only
/*
 * Kernel glue for the BR/EDR remote-name procedure scheduler.
 *
 * All HCI_Remote_Name_Request producers and both completion paths go through
 * this file.  It deliberately does not touch generic HCI command completion
 * or expose a raw HCI passthrough.
 */
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/workqueue.h>

#include <net/bluetooth/bluetooth.h>
#include <net/bluetooth/hci_core.h>
#include <net/bluetooth/mgmt.h>

#include "mgmt_util.h"

static bool hci_name_stopping(struct hci_dev *hdev)
{
	return hci_dev_test_flag(hdev, HCI_POWERING_DOWN) ||
	       hci_dev_test_flag(hdev, HCI_CMD_DRAIN_WORKQUEUE);
}

static bool hci_name_draining(struct hci_dev *hdev)
{
	return hci_dev_test_flag(hdev, HCI_CMD_DRAIN_WORKQUEUE);
}

static int hci_name_send(void *ctx, const unsigned char addr[HCI_NAME_ADDR_LEN],
			 unsigned char pscan_rep_mode, unsigned char pscan_mode,
			 unsigned short clock_offset, unsigned int owners)
{
	struct hci_dev *hdev = ctx;
	struct hci_cp_remote_name_req cp;

	if (hci_name_stopping(hdev))
		return HCI_NAME_SEND_PAUSED;

	/* A queued discovery request must not start after discovery began
	 * stopping.  ACL and resolver work may still use the same entry.
	 */
	if ((owners & HCI_NAME_OWNER_DISCOVERY) &&
	    hdev->discovery.state != DISCOVERY_FINDING &&
	    hdev->discovery.state != DISCOVERY_RESOLVING)
		return HCI_NAME_SEND_STOPPED;

	memset(&cp, 0, sizeof(cp));
	memcpy(cp.bdaddr.b, addr, HCI_NAME_ADDR_LEN);
	cp.pscan_rep_mode = pscan_rep_mode;
	cp.pscan_mode = pscan_mode;
	cp.clock_offset = cpu_to_le16(clock_offset);

	return hci_send_cmd(hdev, HCI_OP_REMOTE_NAME_REQ, sizeof(cp), &cp);
}

static void hci_name_system_failed(void *ctx,
				   const unsigned char addr[HCI_NAME_ADDR_LEN],
				   unsigned int owners, unsigned long acl_token)
{
	struct hci_dev *hdev = ctx;
	bdaddr_t bdaddr;

	if (hci_name_draining(hdev))
		return;

	memcpy(bdaddr.b, addr, HCI_NAME_ADDR_LEN);
	hci_name_system_complete_locked(hdev, &bdaddr, owners, acl_token, NULL,
					0);
}

static const struct hci_name_ops hci_name_ops = {
	.send = hci_name_send,
	.system_failed = hci_name_system_failed,
};

unsigned long long hci_name_now(void)
{
	return div_u64(ktime_get_mono_fast_ns(), NSEC_PER_MSEC);
}

void hci_name_init(struct hci_dev *hdev)
{
	hci_name_state_init(&hdev->name_state);
}

void hci_name_schedule_locked(struct hci_dev *hdev)
{
	struct hci_name_state *st = &hdev->name_state;
	unsigned long long next, now;
	unsigned long delay;

	if (hci_name_draining(hdev))
		return;

	if (st->done_count)
		schedule_work(&hdev->name_work);

	next = hci_name_next_event_ms(st);
	if (!next)
		return;

	now = hci_name_now();
	delay = next > now ? (unsigned long)(next - now) : 0;

	mod_delayed_work(hdev->workqueue, &hdev->name_timeout,
			 msecs_to_jiffies(delay));
}

int hci_name_request_system_locked(struct hci_dev *hdev,
				   const struct hci_cp_remote_name_req *cp,
				   unsigned int owners, unsigned long acl_token)
{
	int err;

	if (hci_name_draining(hdev))
		return -ESHUTDOWN;

	if (owners & HCI_NAME_OWNER_ACL)
		err = hci_name_request_acl(&hdev->name_state, &hci_name_ops,
					   hdev, cp->bdaddr.b,
					   cp->pscan_rep_mode, cp->pscan_mode,
					   le16_to_cpu(cp->clock_offset),
					   acl_token, 0, hci_name_now());
	else
		err = hci_name_request(&hdev->name_state, &hci_name_ops, hdev,
				       cp->bdaddr.b, cp->pscan_rep_mode,
				       cp->pscan_mode,
				       le16_to_cpu(cp->clock_offset), owners, 0,
				       hci_name_now(), NULL);

	hci_name_schedule_locked(hdev);

	return err;
}

int hci_name_request_resolver_locked(struct hci_dev *hdev, bdaddr_t *bdaddr,
				     unsigned long long timeout_ms,
				     unsigned int *waiter_id)
{
	int err;

	if (hci_name_draining(hdev))
		return -ESHUTDOWN;

	err = hci_name_request(&hdev->name_state, &hci_name_ops, hdev,
			       bdaddr->b, 0x01, 0x00, 0, 0, timeout_ms,
			       hci_name_now(), waiter_id);

	/* The MGMT caller sets cmd->user_data from *waiter_id before calling
	 * hci_name_schedule_locked().  In particular, an immediate send
	 * failure can fill the completion batch here, but no worker may run
	 * before the pending command is identifiable.
	 */
	return err;
}

int hci_name_event_locked(struct hci_dev *hdev, struct hci_ev_remote_name *ev,
			  unsigned int *owners, unsigned long *acl_token)
{
	unsigned int name_len = strnlen(ev->name, HCI_MAX_NAME_LENGTH);
	int owned;

	if (hci_name_draining(hdev))
		return 0;

	owned = hci_name_event_acl(&hdev->name_state, &hci_name_ops, hdev,
				   ev->bdaddr.b, ev->status, ev->name, name_len,
				   hci_name_now(), owners, acl_token);

	return owned;
}

int hci_name_cmd_status_locked(struct hci_dev *hdev, bdaddr_t *bdaddr,
			       u8 status, unsigned int *owners,
			       unsigned long *acl_token)
{
	int owned;

	if (hci_name_draining(hdev))
		return 0;

	owned = hci_name_cmd_status_acl(&hdev->name_state, &hci_name_ops, hdev,
					bdaddr->b, status, hci_name_now(),
					owners, acl_token);

	return owned;
}

void hci_name_kick_locked(struct hci_dev *hdev)
{
	if (hci_name_stopping(hdev))
		return;

	hci_name_kick(&hdev->name_state, &hci_name_ops, hdev, hci_name_now());
	hci_name_schedule_locked(hdev);
}

int hci_name_cancel_system_locked(struct hci_dev *hdev, bdaddr_t *bdaddr)
{
	int result;

	if (hci_name_draining(hdev))
		return HCI_NAME_CANCEL_NONE;

	result = hci_name_cancel_system(&hdev->name_state, &hci_name_ops, hdev,
					bdaddr->b, hci_name_now());

	hci_name_schedule_locked(hdev);

	return result;
}

int hci_name_cancel_cc_locked(struct hci_dev *hdev, bdaddr_t *bdaddr, u8 status)
{
	int consumed;

	if (hci_name_draining(hdev))
		return 0;

	consumed = hci_name_cancel_cc(&hdev->name_state, bdaddr->b, status);
	if (consumed && !hdev->name_state.cancel_waiting)
		hci_name_kick_locked(hdev);
	else
		hci_name_schedule_locked(hdev);

	return consumed;
}

void hci_name_cancel_done_locked(struct hci_dev *hdev, int enqueued)
{
	if (hci_dev_test_flag(hdev, HCI_CMD_DRAIN_WORKQUEUE))
		return;

	hci_name_cancel_done(&hdev->name_state, &hci_name_ops, hdev,
			     hci_name_now(), enqueued);
	hci_name_schedule_locked(hdev);
}

void hci_name_cancel_waiter_locked(struct hci_dev *hdev, unsigned int waiter_id)
{
	if (hci_name_draining(hdev))
		return;

	hci_name_cancel_waiter(&hdev->name_state, &hci_name_ops, hdev,
			       waiter_id, hci_name_now());
}

void hci_name_acl_disconnect_locked(struct hci_dev *hdev,
				    unsigned long acl_token)
{
	if (hci_name_draining(hdev))
		return;

	hci_name_acl_disconnect(&hdev->name_state, &hci_name_ops, hdev,
				acl_token, hci_name_now());
	hci_name_schedule_locked(hdev);
}

void hci_name_resume(struct hci_dev *hdev)
{
	if (hci_name_draining(hdev))
		return;

	hci_dev_lock(hdev);
	if (hdev_is_powered(hdev) && !hci_name_stopping(hdev))
		hci_name_kick_locked(hdev);
	hci_dev_unlock(hdev);
}

void hci_name_flush_locked(struct hci_dev *hdev)
{
	hci_name_flush(&hdev->name_state);
}

void hci_name_take_batch_locked(struct hci_dev *hdev,
				struct hci_name_batch *batch)
{
	hci_name_take_batch(&hdev->name_state, batch);
}

void hci_name_batch_process(struct hci_dev *hdev, struct hci_name_batch *batch)
{
	unsigned int i;

	for (i = 0; i < batch->count; i++) {
		const unsigned char *name = NULL;
		unsigned int name_len = 0;
		unsigned int idx = batch->item[i].name_idx;

		if (idx < HCI_NAME_MAX_NAMES && batch->name[idx].used) {
			name = batch->name[idx].name;
			name_len = batch->name[idx].len;
		}

		mgmt_remote_name_result(hdev, batch->item[i].id,
					batch->item[i].result, name, name_len);
	}
}

void hci_name_work(struct work_struct *work)
{
	struct hci_dev *hdev = container_of(work, struct hci_dev, name_work);
	struct hci_name_batch batch;

	if (hci_name_draining(hdev))
		return;

	hci_dev_lock(hdev);
	hci_name_take_batch_locked(hdev, &batch);
	hci_dev_unlock(hdev);

	hci_name_batch_process(hdev, &batch);
}

void hci_name_timeout_work(struct work_struct *work)
{
	struct hci_dev *hdev =
		container_of(work, struct hci_dev, name_timeout.work);
	struct hci_name_batch batch;

	if (hci_name_draining(hdev))
		return;

	hci_dev_lock(hdev);
	hci_name_tick(&hdev->name_state, &hci_name_ops, hdev, hci_name_now());
	hci_name_take_batch_locked(hdev, &batch);
	hci_name_schedule_locked(hdev);
	hci_dev_unlock(hdev);

	hci_name_batch_process(hdev, &batch);
}
