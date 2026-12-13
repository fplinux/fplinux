/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * BR/EDR remote-name procedure scheduler.
 *
 * This file contains no kernel or libc dependencies.  It is compiled both
 * into the kernel and into the host/ARM regression harness so the tested
 * object is the production state machine, not a copy.
 *
 * Invariants:
 *  - at most one remote-name procedure is active per adapter;
 *  - a resolver waiter coalesces only with a queued (not yet sent) entry;
 *  - a system request for the same address coalesces with the active entry
 *    (the resolver itself never joins an already active entry);
 *  - a completed, failed or late HCI event is only accepted for the active
 *    address; anything else is ignored and cannot release the active entry;
 *  - a waiter deadline removes that waiter only; it never releases active.
 */
#ifndef __HCI_NAME_H
#define __HCI_NAME_H

#define HCI_NAME_ADDR_LEN 6
#define HCI_NAME_NAME_LEN 248 /* HCI_MAX_NAME_LENGTH */
#define HCI_NAME_MAX_QUEUE 8
#define HCI_NAME_MAX_WAITERS 16
#define HCI_NAME_MAX_BATCH 16
#define HCI_NAME_MAX_NAMES 2
#define HCI_NAME_NAME_NONE 0xffffffffU

#define HCI_NAME_DEFAULT_TIMEOUT_MS 10000ULL
#define HCI_NAME_MAX_TIMEOUT_MS 60000ULL
#define HCI_NAME_SYSTEM_MAX_AGE_MS 30000ULL

/* A waiter result is either an HCI status (0 = success), or one of the
 * synthetic codes below.  HCI status values used by the name procedure are
 * all below 0x42, so these cannot be confused with a controller status.
 */
#define HCI_NAME_RESULT_TIMEOUT 0xf0
#define HCI_NAME_RESULT_RESET 0xf1
#define HCI_NAME_RESULT_SEND_FAILED 0xf2
#define HCI_NAME_RESULT_NO_NAME 0xf3

/* The send callback uses this for a discovery-owned entry that can no
 * longer start because discovery is stopping/stopped.  The scheduler drops
 * only the discovery ownership and keeps ACL/waiter work in the entry.
 */
#define HCI_NAME_SEND_STOPPED (-108) /* -ESHUTDOWN */
#define HCI_NAME_SEND_PAUSED (-109) /* launch temporarily blocked */

/* System owners may be ORed; zero owners means a resolver request. */
#define HCI_NAME_OWNER_DISCOVERY 0x01
#define HCI_NAME_OWNER_ACL 0x02
#define HCI_NAME_OWNER_SYSTEM (HCI_NAME_OWNER_DISCOVERY | HCI_NAME_OWNER_ACL)

enum {
	HCI_NAME_CANCEL_NONE = 0,
	HCI_NAME_CANCEL_ACTIVE_SYSTEM = 1,
	HCI_NAME_CANCEL_QUEUED_DROPPED = 2,
	HCI_NAME_CANCEL_ACTIVE_KEPT = 3,
};

struct hci_name_waiter {
	unsigned int id;
	unsigned long long deadline_ms;
	int used;
};

struct hci_name_entry {
	int used;
	unsigned char addr[HCI_NAME_ADDR_LEN];
	unsigned char pscan_rep_mode;
	unsigned char pscan_mode;
	unsigned short clock_offset;
	unsigned int owners;
	unsigned long acl_token;
	int acl_retired;
	unsigned int waiter_count;
	unsigned long long seq;
	unsigned long long enqueued_ms;
	unsigned long long system_since_ms;
	struct hci_name_waiter waiters[HCI_NAME_MAX_WAITERS];
};

struct hci_name_name_slot {
	int used;
	unsigned int len;
	unsigned char name[HCI_NAME_NAME_LEN];
};

struct hci_name_done {
	unsigned int id;
	unsigned int result;
	unsigned int name_idx;
};

struct hci_name_state {
	int active;
	struct hci_name_entry active_entry;
	struct hci_name_entry queue[HCI_NAME_MAX_QUEUE];
	unsigned int next_waiter_id;
	unsigned int waiter_count;
	unsigned long long next_seq;
	int in_kick;
	int kick_pending;
	int cancel_waiting;
	int cancel_finished;
	int cancel_terminal;
	int cancel_cc_seen;
	unsigned int cancel_cc_status;
	unsigned char cancel_addr[HCI_NAME_ADDR_LEN];
	struct hci_name_done done[HCI_NAME_MAX_BATCH];
	unsigned int done_count;
	struct hci_name_name_slot names[HCI_NAME_MAX_NAMES];
	unsigned long long stat_sent;
	unsigned long long stat_completed;
	unsigned long long stat_failed;
	unsigned long long stat_dropped;
	unsigned long long stat_late;
	unsigned long long stat_queued;
};

struct hci_name_batch_name {
	int used;
	unsigned int len;
	unsigned char name[HCI_NAME_NAME_LEN];
};

struct hci_name_batch {
	unsigned int count;
	struct hci_name_done item[HCI_NAME_MAX_BATCH];
	struct hci_name_batch_name name[HCI_NAME_MAX_NAMES];
};

struct hci_name_ops {
	/*
	 * Send HCI_Remote_Name_Request for @addr with @owners (0 = resolver).
	 * Called with the adapter lock held.  Returns 0 when the command was
	 * queued, a negative errno otherwise.  HCI_NAME_SEND_STOPPED drops only
	 * discovery ownership and allows ACL/waiter work in the entry to run.
	 * The implementation must not call back into the scheduler except
	 * through hci_name_request(), which is reentrant.
	 */
	int (*send)(void *ctx, const unsigned char addr[HCI_NAME_ADDR_LEN],
		    unsigned char pscan_rep_mode, unsigned char pscan_mode,
		    unsigned short clock_offset, unsigned int owners);

	/*
	 * A queued/active system request failed or aged out.  Called with the
	 * adapter lock held.  @owners is the owner mask that was lost.
	 */
	void (*system_failed)(void *ctx,
			      const unsigned char addr[HCI_NAME_ADDR_LEN],
			      unsigned int owners, unsigned long acl_token);
};

void hci_name_state_init(struct hci_name_state *st);

/*
 * Queue a request.  @owners == 0 queues a resolver waiter; otherwise a
 * discovery/ACL system request.  Returns 0 on success, -22 on invalid input,
 * -28 (-ENOSPC) when the bounded queue or waiter set is full.
 */
int hci_name_request(struct hci_name_state *st, const struct hci_name_ops *ops,
		     void *ctx, const unsigned char addr[HCI_NAME_ADDR_LEN],
		     unsigned char pscan_rep_mode, unsigned char pscan_mode,
		     unsigned short clock_offset, unsigned int owners,
		     unsigned long long timeout_ms, unsigned long long now_ms,
		     unsigned int *waiter_id);
int hci_name_request_acl(struct hci_name_state *st,
			 const struct hci_name_ops *ops, void *ctx,
			 const unsigned char addr[HCI_NAME_ADDR_LEN],
			 unsigned char pscan_rep_mode, unsigned char pscan_mode,
			 unsigned short clock_offset, unsigned long acl_token,
			 unsigned long long timeout_ms,
			 unsigned long long now_ms);

/*
 * Consume an HCI_Remote_Name_Request_Complete event.  Returns 1 when the
 * event belongs to the active procedure, 2 when it is the terminal cancel
 * event for a frozen procedure whose active entry was already completed,
 * and 0 when it is late/unrelated (active is not touched).  On 1 the caller
 * still runs the normal system handler when *owners is non-zero; on 1/2 it
 * must call hci_name_kick() afterwards.  Resolver completions are collected
 * in hci_name_take_batch().
 */
int hci_name_event(struct hci_name_state *st, const struct hci_name_ops *ops,
		   void *ctx, const unsigned char addr[HCI_NAME_ADDR_LEN],
		   unsigned int status, const unsigned char *name,
		   unsigned int name_len, unsigned long long now_ms,
		   unsigned int *owners);
int hci_name_event_acl(struct hci_name_state *st,
		       const struct hci_name_ops *ops, void *ctx,
		       const unsigned char addr[HCI_NAME_ADDR_LEN],
		       unsigned int status, const unsigned char *name,
		       unsigned int name_len, unsigned long long now_ms,
		       unsigned int *owners, unsigned long *acl_token);

/*
 * Consume a failed HCI Command Status for the remote-name opcode.  Returns 1
 * when it belongs to the active procedure.  On success the caller runs the
 * normal system failure handling when *owners is non-zero, then calls
 * hci_name_kick().
 */
int hci_name_cmd_status(struct hci_name_state *st,
			const struct hci_name_ops *ops, void *ctx,
			const unsigned char addr[HCI_NAME_ADDR_LEN],
			unsigned int status, unsigned long long now_ms,
			unsigned int *owners);
int hci_name_cmd_status_acl(struct hci_name_state *st,
			    const struct hci_name_ops *ops, void *ctx,
			    const unsigned char addr[HCI_NAME_ADDR_LEN],
			    unsigned int status, unsigned long long now_ms,
			    unsigned int *owners, unsigned long *acl_token);

void hci_name_kick(struct hci_name_state *st, const struct hci_name_ops *ops,
		   void *ctx, unsigned long long now_ms);

/* Expire waiter deadlines and bounded system-queue ages. */
void hci_name_tick(struct hci_name_state *st, const struct hci_name_ops *ops,
		   void *ctx, unsigned long long now_ms);

/*
 * A discovery stop wants to cancel @addr.  A resolver-only active procedure
 * is never touched.  A queued system request is dropped without an HCI
 * cancel; a queued entry that still has resolver waiters is kept as
 * resolver-only.  Only an active system procedure returns ACTIVE_SYSTEM so
 * the caller may issue the existing system-owned 0x041a.
 */
int hci_name_cancel_system(struct hci_name_state *st,
			   const struct hci_name_ops *ops, void *ctx,
			   const unsigned char addr[HCI_NAME_ADDR_LEN],
			   unsigned long long now_ms);

/* RX Command Complete for 0x041a.  Returns 1 only for the cancel peer this
 * service is waiting for.  The status is the controller CC status, not the
 * sync helper's negative errno.
 */
int hci_name_cancel_cc(struct hci_name_state *st,
		       const unsigned char addr[HCI_NAME_ADDR_LEN],
		       unsigned int status);

/* Report whether the 0x041a command was actually enqueued.  A false value
 * proves no Command Complete can arrive and releases the freeze; true keeps
 * the freeze until the RX CC and terminal event are both seen.
 */
void hci_name_cancel_done(struct hci_name_state *st,
			  const struct hci_name_ops *ops, void *ctx,
			  unsigned long long now_ms, int enqueued);

/* A connection instance went away: drop ACL ownership that belongs to it. */
void hci_name_acl_disconnect(struct hci_name_state *st,
			     const struct hci_name_ops *ops, void *ctx,
			     unsigned long acl_token,
			     unsigned long long now_ms);

/* Remove one resolver waiter without sending any HCI cancel. */
void hci_name_cancel_waiter(struct hci_name_state *st,
			    const struct hci_name_ops *ops, void *ctx,
			    unsigned int waiter_id, unsigned long long now_ms);

/* Adapter close/reset: drop active and queued state without any HCI cancel. */
void hci_name_flush(struct hci_name_state *st);

/* Copy and clear collected waiter completions (caller holds the adapter lock). */
void hci_name_take_batch(struct hci_name_state *st,
			 struct hci_name_batch *batch);

/* Earliest deadline in absolute milliseconds, or 0 when no timer is needed. */
unsigned long long hci_name_next_event_ms(const struct hci_name_state *st);

unsigned int hci_name_waiter_count(const struct hci_name_state *st);

#endif /* __HCI_NAME_H */
