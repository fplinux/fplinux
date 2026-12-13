// SPDX-License-Identifier: GPL-2.0-only
/*
 * BR/EDR remote-name procedure scheduler.
 *
 * The file deliberately has no kernel or libc includes: the kernel glue and
 * the host/ARM regression tests build this exact translation unit.
 */
#ifdef __KERNEL__
#include <net/bluetooth/hci_name.h>
#else
#include "hci_name.h"
#endif

static int name_request(struct hci_name_state *st,
			const struct hci_name_ops *ops, void *ctx,
			const unsigned char addr[HCI_NAME_ADDR_LEN],
			unsigned char pscan_rep_mode, unsigned char pscan_mode,
			unsigned short clock_offset, unsigned int owners,
			unsigned long acl_token, unsigned long long timeout_ms,
			unsigned long long now_ms, unsigned int *waiter_id);
static int name_event(struct hci_name_state *st, const struct hci_name_ops *ops,
		      void *ctx, const unsigned char addr[HCI_NAME_ADDR_LEN],
		      unsigned int status, const unsigned char *name,
		      unsigned int name_len, unsigned long long now_ms,
		      unsigned int *owners, unsigned long *acl_token);
static int name_status(struct hci_name_state *st,
		       const struct hci_name_ops *ops, void *ctx,
		       const unsigned char addr[HCI_NAME_ADDR_LEN],
		       unsigned int status, unsigned long long now_ms,
		       unsigned int *owners, unsigned long *acl_token);

static int name_addr_eq(const unsigned char a[HCI_NAME_ADDR_LEN],
			const unsigned char b[HCI_NAME_ADDR_LEN])
{
	int i;

	for (i = 0; i < HCI_NAME_ADDR_LEN; i++)
		if (a[i] != b[i])
			return 0;

	return 1;
}

static void name_copy(unsigned char *dst, const unsigned char *src,
		      unsigned int len)
{
	unsigned int i;

	for (i = 0; i < len; i++)
		dst[i] = src[i];
}

static void name_zero(void *ptr, unsigned int len)
{
	unsigned char *p = ptr;
	unsigned int i;

	for (i = 0; i < len; i++)
		p[i] = 0;
}

static struct hci_name_entry *
name_queue_find(struct hci_name_state *st,
		const unsigned char addr[HCI_NAME_ADDR_LEN])
{
	int i;

	for (i = 0; i < HCI_NAME_MAX_QUEUE; i++) {
		struct hci_name_entry *e = &st->queue[i];

		if (e->used && name_addr_eq(e->addr, addr))
			return e;
	}

	return (void *)0;
}

static int name_acl_compatible(const struct hci_name_entry *e,
			       unsigned long acl_token)
{
	if (e->acl_retired)
		return 0;
	if (!(e->owners & HCI_NAME_OWNER_ACL))
		return 1;
	if (!e->acl_token || !acl_token)
		return 1;
	return e->acl_token == acl_token;
}

static struct hci_name_entry *
name_queue_find_acl(struct hci_name_state *st,
		    const unsigned char addr[HCI_NAME_ADDR_LEN],
		    unsigned long acl_token)
{
	int i;

	for (i = 0; i < HCI_NAME_MAX_QUEUE; i++) {
		struct hci_name_entry *e = &st->queue[i];

		if (e->used && name_addr_eq(e->addr, addr) &&
		    name_acl_compatible(e, acl_token))
			return e;
	}

	return (void *)0;
}

static struct hci_name_entry *name_queue_alloc(struct hci_name_state *st)
{
	int i;

	for (i = 0; i < HCI_NAME_MAX_QUEUE; i++) {
		if (!st->queue[i].used) {
			struct hci_name_entry *e = &st->queue[i];

			name_zero(e, sizeof(*e));
			e->used = 1;
			e->seq = ++st->next_seq;
			return e;
		}
	}

	return (void *)0;
}

static struct hci_name_entry *name_queue_first(struct hci_name_state *st)
{
	struct hci_name_entry *first = (void *)0;
	int i;

	for (i = 0; i < HCI_NAME_MAX_QUEUE; i++) {
		struct hci_name_entry *e = &st->queue[i];

		if (!e->used)
			continue;
		if (!first || e->seq < first->seq)
			first = e;
	}

	return first;
}

static void name_record_done(struct hci_name_state *st, unsigned int id,
			     unsigned int result, unsigned int name_idx)
{
	if (st->done_count >= HCI_NAME_MAX_BATCH)
		return;

	st->done[st->done_count].id = id;
	st->done[st->done_count].result = result;
	st->done[st->done_count].name_idx = name_idx;
	st->done_count++;
}

static unsigned int name_store(struct hci_name_state *st,
			       const unsigned char *name, unsigned int name_len)
{
	int i;

	for (i = 0; i < HCI_NAME_MAX_NAMES; i++) {
		struct hci_name_name_slot *slot = &st->names[i];

		if (slot->used)
			continue;

		if (name_len > HCI_NAME_NAME_LEN)
			name_len = HCI_NAME_NAME_LEN;
		slot->used = 1;
		slot->len = name_len;
		name_copy(slot->name, name, name_len);
		return i;
	}

	return HCI_NAME_NAME_NONE;
}

static void name_complete_waiters(struct hci_name_state *st,
				  struct hci_name_entry *e, unsigned int result,
				  const unsigned char *name,
				  unsigned int name_len)
{
	unsigned int name_idx = HCI_NAME_NAME_NONE;
	int i;
	int completed = 0;

	if (result == 0 && name && e->waiter_count) {
		name_idx = name_store(st, name, name_len);
		if (name_idx == HCI_NAME_NAME_NONE)
			/* Never attach one peer's name to another result. */
			result = HCI_NAME_RESULT_NO_NAME;
	}

	for (i = 0; i < HCI_NAME_MAX_WAITERS; i++) {
		struct hci_name_waiter *w = &e->waiters[i];

		if (!w->used)
			continue;

		name_record_done(st, w->id, result, name_idx);
		w->used = 0;
		e->waiter_count--;
		st->waiter_count--;
		completed++;
	}

	if (completed && result)
		st->stat_failed++;
}

static int name_add_waiter(struct hci_name_state *st, struct hci_name_entry *e,
			   unsigned long long timeout_ms,
			   unsigned long long now_ms, unsigned int *waiter_id)
{
	struct hci_name_waiter *w = (void *)0;
	unsigned int id;
	int i;

	if (st->waiter_count + st->done_count >= HCI_NAME_MAX_WAITERS)
		return -28; /* -ENOSPC, including undrained results */

	for (i = 0; i < HCI_NAME_MAX_WAITERS; i++) {
		if (!e->waiters[i].used) {
			w = &e->waiters[i];
			break;
		}
	}

	if (!w)
		return -28;

	if (!timeout_ms)
		timeout_ms = HCI_NAME_DEFAULT_TIMEOUT_MS;
	if (timeout_ms > HCI_NAME_MAX_TIMEOUT_MS)
		timeout_ms = HCI_NAME_MAX_TIMEOUT_MS;

	id = ++st->next_waiter_id;
	if (!id)
		id = ++st->next_waiter_id;

	w->id = id;
	w->deadline_ms = now_ms + timeout_ms;
	w->used = 1;
	e->waiter_count++;
	st->waiter_count++;

	if (waiter_id)
		*waiter_id = id;

	return 0;
}

static void name_expire_waiters(struct hci_name_state *st,
				struct hci_name_entry *e,
				unsigned long long now_ms);

static void name_kick_locked(struct hci_name_state *st,
			     const struct hci_name_ops *ops, void *ctx,
			     unsigned long long now_ms)
{
	int err;

	if (st->in_kick || st->cancel_waiting)
		return;

	st->in_kick = 1;

	for (;;) {
		struct hci_name_entry *e;
		unsigned int owners;

		if (st->active)
			break;

		e = name_queue_first(st);
		if (!e)
			break;

		/* A delayed timer must not send an already expired queued
		 * request.  Expire waiter deadlines and system age first.
		 */
		owners = e->owners;
		name_expire_waiters(st, e, now_ms);
		if (owners &&
		    now_ms - e->system_since_ms >= HCI_NAME_SYSTEM_MAX_AGE_MS) {
			e->owners = 0;
			e->system_since_ms = 0;
			ops->system_failed(ctx, e->addr, owners, e->acl_token);
		}
		if (!e->owners && !e->waiter_count) {
			name_zero(e, sizeof(*e));
			st->stat_dropped++;
			continue;
		}

		err = ops->send(ctx, e->addr, e->pscan_rep_mode, e->pscan_mode,
				e->clock_offset, e->owners);
		if (err == HCI_NAME_SEND_PAUSED)
			break;

		/* Discovery stopped while this entry was queued: drop only
		 * discovery ownership; ACL/waiter work stays in the entry.
		 */
		if (err == HCI_NAME_SEND_STOPPED &&
		    (e->owners & HCI_NAME_OWNER_DISCOVERY)) {
			unsigned int dropped = HCI_NAME_OWNER_DISCOVERY;

			e->owners &= ~dropped;
			if (!e->owners && !e->waiter_count) {
				unsigned char addr[HCI_NAME_ADDR_LEN];

				name_copy(addr, e->addr, HCI_NAME_ADDR_LEN);
				name_zero(e, sizeof(*e));
				st->stat_dropped++;
				ops->system_failed(ctx, addr, dropped, 0);
				continue;
			}

			ops->system_failed(ctx, e->addr, dropped, 0);
			err = ops->send(ctx, e->addr, e->pscan_rep_mode,
					e->pscan_mode, e->clock_offset,
					e->owners);
			if (err == HCI_NAME_SEND_PAUSED)
				break;
		}

		if (!err) {
			st->active_entry = *e;
			name_zero(e, sizeof(*e));
			st->active = 1;
			st->stat_sent++;
			break;
		}

		/* The command never left the host.  Release the queue slot
		 * before notifying system handlers, because their failure path
		 * can reenter hci_name_request() for the next peer.
		 */
		{
			struct hci_name_entry failed = *e;

			name_zero(e, sizeof(*e));
			st->stat_dropped++;
			if (failed.owners)
				ops->system_failed(ctx, failed.addr,
						   failed.owners,
						   failed.acl_token);
			name_complete_waiters(st, &failed,
					      HCI_NAME_RESULT_SEND_FAILED,
					      (void *)0, 0);
		}
	}

	st->in_kick = 0;
}

void hci_name_state_init(struct hci_name_state *st)
{
	name_zero(st, sizeof(*st));
}

int hci_name_request(struct hci_name_state *st, const struct hci_name_ops *ops,
		     void *ctx, const unsigned char addr[HCI_NAME_ADDR_LEN],
		     unsigned char pscan_rep_mode, unsigned char pscan_mode,
		     unsigned short clock_offset, unsigned int owners,
		     unsigned long long timeout_ms, unsigned long long now_ms,
		     unsigned int *waiter_id)
{
	return name_request(st, ops, ctx, addr, pscan_rep_mode, pscan_mode,
			    clock_offset, owners, 0, timeout_ms, now_ms,
			    waiter_id);
}

int hci_name_request_acl(struct hci_name_state *st,
			 const struct hci_name_ops *ops, void *ctx,
			 const unsigned char addr[HCI_NAME_ADDR_LEN],
			 unsigned char pscan_rep_mode, unsigned char pscan_mode,
			 unsigned short clock_offset, unsigned long acl_token,
			 unsigned long long timeout_ms,
			 unsigned long long now_ms)
{
	return name_request(st, ops, ctx, addr, pscan_rep_mode, pscan_mode,
			    clock_offset, HCI_NAME_OWNER_ACL, acl_token,
			    timeout_ms, now_ms, (void *)0);
}

static int name_request(struct hci_name_state *st,
			const struct hci_name_ops *ops, void *ctx,
			const unsigned char addr[HCI_NAME_ADDR_LEN],
			unsigned char pscan_rep_mode, unsigned char pscan_mode,
			unsigned short clock_offset, unsigned int owners,
			unsigned long acl_token, unsigned long long timeout_ms,
			unsigned long long now_ms, unsigned int *waiter_id)
{
	struct hci_name_entry *e;
	int is_resolver = (owners == 0);
	int created = 0;
	int err;

	if (waiter_id)
		*waiter_id = 0;
	if (!addr)
		return -22;

	/* A system request for the address that is already active coalesces
	 * with the active procedure: no second 0x0419 is sent.  The resolver
	 * is intentionally not allowed to do this.
	 */
	if (!is_resolver && st->active &&
	    name_addr_eq(st->active_entry.addr, addr) && !st->cancel_waiting &&
	    !((owners & HCI_NAME_OWNER_DISCOVERY) &&
	      !st->active_entry.owners) &&
	    (!(owners & HCI_NAME_OWNER_ACL) ||
	     name_acl_compatible(&st->active_entry, acl_token))) {
		if (!st->active_entry.owners)
			st->active_entry.system_since_ms = now_ms;
		st->active_entry.owners |= owners;
		if ((owners & HCI_NAME_OWNER_ACL) && acl_token)
			st->active_entry.acl_token = acl_token;
		return 0;
	}

	e = (owners & HCI_NAME_OWNER_ACL) ?
		    name_queue_find_acl(st, addr, acl_token) :
		    name_queue_find(st, addr);

	if (is_resolver) {
		if (!e) {
			e = name_queue_alloc(st);
			if (!e)
				return -28;
			created = 1;
			name_copy(e->addr, addr, HCI_NAME_ADDR_LEN);
			e->pscan_rep_mode = pscan_rep_mode;
			e->pscan_mode = pscan_mode;
			e->clock_offset = clock_offset;
			e->enqueued_ms = now_ms;
			st->stat_queued++;
		}

		err = name_add_waiter(st, e, timeout_ms, now_ms, waiter_id);
		if (err) {
			if (created && !e->waiter_count && !e->owners) {
				name_zero(e, sizeof(*e));
				st->stat_queued--;
			}
			return err;
		}
	} else {
		if (e) {
			if (!e->owners)
				e->system_since_ms = now_ms;
			e->owners |= owners;
			if ((owners & HCI_NAME_OWNER_ACL) && acl_token)
				e->acl_token = acl_token;
			return 0;
		}

		e = name_queue_alloc(st);
		if (!e)
			return -28;
		name_copy(e->addr, addr, HCI_NAME_ADDR_LEN);
		e->pscan_rep_mode = pscan_rep_mode;
		e->pscan_mode = pscan_mode;
		e->clock_offset = clock_offset;
		e->owners = owners;
		e->acl_token = (owners & HCI_NAME_OWNER_ACL) ? acl_token : 0;
		e->enqueued_ms = now_ms;
		e->system_since_ms = now_ms;
		st->stat_queued++;
	}

	if (!st->in_kick)
		name_kick_locked(st, ops, ctx, now_ms);

	/* A system request that was sent immediately and failed is gone from
	 * both the active slot and the queue.  Report the send failure to the
	 * caller so discovery can take its normal "could not start" path; a
	 * later queued failure is reported through system_failed().
	 */
	if (!is_resolver &&
	    (!st->active || !name_addr_eq(st->active_entry.addr, addr)) &&
	    !name_queue_find(st, addr))
		return -5; /* -EIO */

	return 0;
}

static void name_cancel_maybe_release(struct hci_name_state *st)
{
	if (st->cancel_waiting && st->cancel_finished && st->cancel_terminal) {
		st->cancel_waiting = 0;
		st->cancel_finished = 0;
		st->cancel_terminal = 0;
	}
}

int hci_name_event(struct hci_name_state *st, const struct hci_name_ops *ops,
		   void *ctx, const unsigned char addr[HCI_NAME_ADDR_LEN],
		   unsigned int status, const unsigned char *name,
		   unsigned int name_len, unsigned long long now_ms,
		   unsigned int *owners)
{
	return name_event(st, ops, ctx, addr, status, name, name_len, now_ms,
			  owners, (void *)0);
}

int hci_name_event_acl(struct hci_name_state *st,
		       const struct hci_name_ops *ops, void *ctx,
		       const unsigned char addr[HCI_NAME_ADDR_LEN],
		       unsigned int status, const unsigned char *name,
		       unsigned int name_len, unsigned long long now_ms,
		       unsigned int *owners, unsigned long *acl_token)
{
	return name_event(st, ops, ctx, addr, status, name, name_len, now_ms,
			  owners, acl_token);
}

static int name_event(struct hci_name_state *st, const struct hci_name_ops *ops,
		      void *ctx, const unsigned char addr[HCI_NAME_ADDR_LEN],
		      unsigned int status, const unsigned char *name,
		      unsigned int name_len, unsigned long long now_ms,
		      unsigned int *owners, unsigned long *acl_token)
{
	int terminal;

	(void)ops;
	(void)ctx;

	if (owners)
		*owners = 0;
	if (acl_token)
		*acl_token = 0;

	terminal = st->cancel_waiting && status == 0x02 &&
		   name_addr_eq(st->cancel_addr, addr);

	if (!st->active || !name_addr_eq(st->active_entry.addr, addr)) {
		if (terminal) {
			/* Terminal seen, but the cancel command may not have
			 * finished yet.  Do not release the freeze early.
			 */
			st->cancel_terminal = 1;
			name_cancel_maybe_release(st);
			return 2;
		}
		st->stat_late++;
		return 0;
	}

	if (owners)
		*owners = st->active_entry.owners;
	if (acl_token)
		*acl_token = st->active_entry.acl_token;

	/* The timer may have been delayed.  Expired waiters get timeout, not
	 * a later success; the active procedure is still consumed below.
	 */
	name_expire_waiters(st, &st->active_entry, now_ms);

	name_complete_waiters(st, &st->active_entry, status,
			      status ? (void *)0 : name, name_len);
	st->active = 0;
	st->stat_completed++;

	if (terminal) {
		st->cancel_terminal = 1;
		name_cancel_maybe_release(st);
	}

	return 1;
}

int hci_name_cmd_status(struct hci_name_state *st,
			const struct hci_name_ops *ops, void *ctx,
			const unsigned char addr[HCI_NAME_ADDR_LEN],
			unsigned int status, unsigned long long now_ms,
			unsigned int *owners)
{
	return name_status(st, ops, ctx, addr, status, now_ms, owners,
			   (void *)0);
}

int hci_name_cmd_status_acl(struct hci_name_state *st,
			    const struct hci_name_ops *ops, void *ctx,
			    const unsigned char addr[HCI_NAME_ADDR_LEN],
			    unsigned int status, unsigned long long now_ms,
			    unsigned int *owners, unsigned long *acl_token)
{
	return name_status(st, ops, ctx, addr, status, now_ms, owners,
			   acl_token);
}

static int name_status(struct hci_name_state *st,
		       const struct hci_name_ops *ops, void *ctx,
		       const unsigned char addr[HCI_NAME_ADDR_LEN],
		       unsigned int status, unsigned long long now_ms,
		       unsigned int *owners, unsigned long *acl_token)
{
	(void)ops;
	(void)ctx;

	if (owners)
		*owners = 0;
	if (acl_token)
		*acl_token = 0;

	if (!st->active || !name_addr_eq(st->active_entry.addr, addr)) {
		st->stat_late++;
		return 0;
	}

	if (owners)
		*owners = st->active_entry.owners;
	if (acl_token)
		*acl_token = st->active_entry.acl_token;

	name_expire_waiters(st, &st->active_entry, now_ms);
	name_complete_waiters(st, &st->active_entry, status, (void *)0, 0);
	st->active = 0;
	st->stat_failed++;

	return 1;
}

void hci_name_kick(struct hci_name_state *st, const struct hci_name_ops *ops,
		   void *ctx, unsigned long long now_ms)
{
	name_kick_locked(st, ops, ctx, now_ms);
}

static void name_expire_waiters(struct hci_name_state *st,
				struct hci_name_entry *e,
				unsigned long long now_ms)
{
	int i;

	for (i = 0; i < HCI_NAME_MAX_WAITERS; i++) {
		struct hci_name_waiter *w = &e->waiters[i];

		if (!w->used || w->deadline_ms > now_ms)
			continue;

		name_record_done(st, w->id, HCI_NAME_RESULT_TIMEOUT,
				 HCI_NAME_NAME_NONE);
		w->used = 0;
		e->waiter_count--;
		st->waiter_count--;
		st->stat_failed++;
	}
}

void hci_name_tick(struct hci_name_state *st, const struct hci_name_ops *ops,
		   void *ctx, unsigned long long now_ms)
{
	int i;
	int removed = 0;

	if (st->active) {
		unsigned int owners = st->active_entry.owners;

		name_expire_waiters(st, &st->active_entry, now_ms);

		if (owners && now_ms - st->active_entry.system_since_ms >=
				      HCI_NAME_SYSTEM_MAX_AGE_MS) {
			st->active_entry.owners = 0;
			st->active_entry.system_since_ms = 0;
			ops->system_failed(ctx, st->active_entry.addr, owners,
					   st->active_entry.acl_token);
		}
	}

	for (i = 0; i < HCI_NAME_MAX_QUEUE; i++) {
		struct hci_name_entry *e = &st->queue[i];
		unsigned int owners;

		if (!e->used)
			continue;

		owners = e->owners;
		if (owners &&
		    now_ms - e->system_since_ms >= HCI_NAME_SYSTEM_MAX_AGE_MS) {
			e->owners = 0;
			e->system_since_ms = 0;
			ops->system_failed(ctx, e->addr, owners, e->acl_token);
		}

		name_expire_waiters(st, e, now_ms);

		if (!e->owners && !e->waiter_count) {
			name_zero(e, sizeof(*e));
			st->stat_dropped++;
			removed = 1;
		}
	}

	if (removed || !st->active)
		name_kick_locked(st, ops, ctx, now_ms);
}

int hci_name_cancel_system(struct hci_name_state *st,
			   const struct hci_name_ops *ops, void *ctx,
			   const unsigned char addr[HCI_NAME_ADDR_LEN],
			   unsigned long long now_ms)
{
	struct hci_name_entry *e;
	unsigned int owners;
	int i;

	if (st->active && name_addr_eq(st->active_entry.addr, addr) &&
	    (st->active_entry.owners & HCI_NAME_OWNER_DISCOVERY)) {
		/* ACL or a live resolver waiter still owns the in-flight
		 * procedure: drop only discovery and do not send 0x041a.
		 */
		if ((st->active_entry.owners & HCI_NAME_OWNER_ACL) ||
		    st->active_entry.waiter_count) {
			st->active_entry.owners &= ~HCI_NAME_OWNER_DISCOVERY;
			ops->system_failed(ctx, addr, HCI_NAME_OWNER_DISCOVERY,
					   0);
			return HCI_NAME_CANCEL_ACTIVE_KEPT;
		}

		/* Freeze procedure changes until the cancel command and the
		 * terminal 0x07 (status 0x02) for this address complete.
		 */
		st->cancel_waiting = 1;
		st->cancel_finished = 0;
		st->cancel_terminal = 0;
		st->cancel_cc_seen = 0;
		st->cancel_cc_status = 0;
		name_copy(st->cancel_addr, addr, HCI_NAME_ADDR_LEN);
		return HCI_NAME_CANCEL_ACTIVE_SYSTEM;
	}

	for (i = 0; i < HCI_NAME_MAX_QUEUE; i++) {
		e = &st->queue[i];
		if (e->used && name_addr_eq(e->addr, addr) &&
		    (e->owners & HCI_NAME_OWNER_DISCOVERY))
			break;
	}
	if (i == HCI_NAME_MAX_QUEUE)
		return HCI_NAME_CANCEL_NONE;

	/* Drop only discovery ownership.  A coalesced ACL request and any
	 * resolver waiter keep their place and may still run.
	 */
	owners = e->owners & HCI_NAME_OWNER_DISCOVERY;
	e->owners &= ~HCI_NAME_OWNER_DISCOVERY;
	if (!e->owners)
		e->system_since_ms = 0;

	ops->system_failed(ctx, addr, owners, e->acl_token);

	if (!e->owners && !e->waiter_count) {
		name_zero(e, sizeof(*e));
		st->stat_dropped++;
	}

	if (!st->in_kick)
		name_kick_locked(st, ops, ctx, now_ms);

	return HCI_NAME_CANCEL_QUEUED_DROPPED;
}

int hci_name_cancel_cc(struct hci_name_state *st,
		       const unsigned char addr[HCI_NAME_ADDR_LEN],
		       unsigned int status)
{
	if (!st->cancel_waiting || !name_addr_eq(st->cancel_addr, addr))
		return 0;

	st->cancel_cc_seen = 1;
	st->cancel_cc_status = status;

	if (status) {
		/* Controller Command Complete failure: no terminal owed. */
		st->cancel_waiting = 0;
		st->cancel_finished = 0;
		st->cancel_terminal = 0;
	} else {
		/* CC success: cancel accepted; terminal still required. */
		st->cancel_finished = 1;
		name_cancel_maybe_release(st);
	}

	return 1;
}

void hci_name_cancel_done(struct hci_name_state *st,
			  const struct hci_name_ops *ops, void *ctx,
			  unsigned long long now_ms, int enqueued)
{
	if (!st->cancel_waiting)
		return;

	if (!enqueued) {
		/* The command never entered the controller queue, so no
		 * Command Complete can arrive.  This is explicit, not an
		 * errno interpretation after a sync wait.
		 */
		st->cancel_waiting = 0;
		st->cancel_finished = 0;
		st->cancel_terminal = 0;
		st->cancel_cc_seen = 0;
		st->cancel_cc_status = 0;
	} else {
		name_cancel_maybe_release(st);
	}

	if (!st->in_kick)
		name_kick_locked(st, ops, ctx, now_ms);
}

void hci_name_acl_disconnect(struct hci_name_state *st,
			     const struct hci_name_ops *ops, void *ctx,
			     unsigned long acl_token, unsigned long long now_ms)
{
	struct hci_name_entry *e;
	int i;

	if (!acl_token)
		return;

	if (st->active && st->active_entry.acl_token == acl_token &&
	    (st->active_entry.owners & HCI_NAME_OWNER_ACL)) {
		st->active_entry.owners &= ~HCI_NAME_OWNER_ACL;
		st->active_entry.acl_token = 0;
		st->active_entry.acl_retired = 1;
	}

	for (i = 0; i < HCI_NAME_MAX_QUEUE; i++) {
		e = &st->queue[i];
		if (!e->used || e->acl_token != acl_token ||
		    !(e->owners & HCI_NAME_OWNER_ACL))
			continue;

		e->owners &= ~HCI_NAME_OWNER_ACL;
		e->acl_token = 0;
		e->acl_retired = 1;

		if (!e->owners && !e->waiter_count) {
			name_zero(e, sizeof(*e));
			st->stat_dropped++;
		}
	}

	if (!st->in_kick)
		name_kick_locked(st, ops, ctx, now_ms);
}

void hci_name_cancel_waiter(struct hci_name_state *st,
			    const struct hci_name_ops *ops, void *ctx,
			    unsigned int waiter_id, unsigned long long now_ms)
{
	int i;
	int j;

	(void)ops;
	(void)ctx;
	(void)now_ms;

	for (j = 0; j < HCI_NAME_MAX_WAITERS; j++) {
		struct hci_name_waiter *w = &st->active_entry.waiters[j];

		if (!st->active || !w->used || w->id != waiter_id)
			continue;
		w->used = 0;
		st->active_entry.waiter_count--;
		st->waiter_count--;
	}

	for (i = 0; i < HCI_NAME_MAX_QUEUE; i++) {
		struct hci_name_entry *e = &st->queue[i];

		if (!e->used)
			continue;

		for (j = 0; j < HCI_NAME_MAX_WAITERS; j++) {
			struct hci_name_waiter *w = &e->waiters[j];

			if (!w->used || w->id != waiter_id)
				continue;
			w->used = 0;
			e->waiter_count--;
			st->waiter_count--;
		}

		if (!e->owners && !e->waiter_count) {
			name_zero(e, sizeof(*e));
			st->stat_dropped++;
		}
	}
}

void hci_name_flush(struct hci_name_state *st)
{
	int i;

	st->active = 0;
	name_zero(&st->active_entry, sizeof(st->active_entry));

	for (i = 0; i < HCI_NAME_MAX_QUEUE; i++)
		name_zero(&st->queue[i], sizeof(st->queue[i]));
	for (i = 0; i < HCI_NAME_MAX_NAMES; i++)
		name_zero(&st->names[i], sizeof(st->names[i]));

	st->waiter_count = 0;
	st->done_count = 0;
	st->in_kick = 0;
	st->cancel_waiting = 0;
	st->cancel_finished = 0;
	st->cancel_terminal = 0;
	st->cancel_cc_seen = 0;
	st->cancel_cc_status = 0;
	name_zero(st->cancel_addr, sizeof(st->cancel_addr));
}

void hci_name_take_batch(struct hci_name_state *st,
			 struct hci_name_batch *batch)
{
	unsigned int i;

	batch->count = st->done_count;

	for (i = 0; i < HCI_NAME_MAX_NAMES; i++) {
		batch->name[i].used = st->names[i].used;
		batch->name[i].len = st->names[i].len;
		if (st->names[i].used)
			name_copy(batch->name[i].name, st->names[i].name,
				  st->names[i].len);
		name_zero(&st->names[i], sizeof(st->names[i]));
	}

	for (i = 0; i < st->done_count; i++)
		batch->item[i] = st->done[i];

	st->done_count = 0;
}

unsigned long long hci_name_next_event_ms(const struct hci_name_state *st)
{
	unsigned long long next = 0;
	int i;
	int j;

	if (st->active) {
		for (j = 0; j < HCI_NAME_MAX_WAITERS; j++) {
			unsigned long long deadline;

			if (!st->active_entry.waiters[j].used)
				continue;
			deadline = st->active_entry.waiters[j].deadline_ms;
			if (!next || deadline < next)
				next = deadline;
		}

		if (st->active_entry.owners) {
			unsigned long long deadline =
				st->active_entry.system_since_ms +
				HCI_NAME_SYSTEM_MAX_AGE_MS;

			if (!next || deadline < next)
				next = deadline;
		}
	}

	for (i = 0; i < HCI_NAME_MAX_QUEUE; i++) {
		const struct hci_name_entry *e = &st->queue[i];

		if (!e->used)
			continue;

		for (j = 0; j < HCI_NAME_MAX_WAITERS; j++) {
			unsigned long long deadline;

			if (!e->waiters[j].used)
				continue;
			deadline = e->waiters[j].deadline_ms;
			if (!next || deadline < next)
				next = deadline;
		}

		if (e->owners) {
			unsigned long long deadline =
				e->system_since_ms + HCI_NAME_SYSTEM_MAX_AGE_MS;

			if (!next || deadline < next)
				next = deadline;
		}
	}

	return next;
}

unsigned int hci_name_waiter_count(const struct hci_name_state *st)
{
	return st->waiter_count;
}
