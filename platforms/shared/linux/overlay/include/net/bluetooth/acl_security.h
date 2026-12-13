/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Live Classic ACL security upgrade state.
 *
 * The state machine tracks only the opt-in procedure started by
 * BT_SECURITY_UPGRADE.  A baseline caller may wait on the owned procedure
 * without taking ownership of its command.
 */
#ifndef __ACL_SECURITY_H
#define __ACL_SECURITY_H

#include <linux/spinlock.h>
#include <net/bluetooth/bluetooth.h>

struct hci_conn;

enum bt_acl_sec_phase {
	BT_ACL_SEC_NONE = 0,
	BT_ACL_SEC_AUTH,
	BT_ACL_SEC_ENCRYPT,
	BT_ACL_SEC_DONE,
	BT_ACL_SEC_FAILED,
};

struct bt_acl_sec_deferred {
	u8 level;
	u8 auth_type;
	bool initiator;
};

struct bt_acl_sec_state {
	spinlock_t lock;
	u8 phase;
	u32 gen;
	u32 baseline_count;
	u32 procedure_gen;
	struct bt_acl_sec_deferred deferred;
	u32 delivery_count;
	u32 cookie;
	u32 followup_cookie;
	u32 auth_cookie;
	u32 auth_instance;
	bool auth_accepted;
	bool auth_followup;
	bool owned;
	bool dispatch;
	bool followup_policy;
	bool followup_pending;
	bool baseline_waiter;
	bool read_barrier;
	int error;
};

struct bt_acl_sec_auth_info {
	u32 cookie;
	bool followup;
};

void bt_acl_sec_init(struct bt_acl_sec_state *st);
u32 bt_acl_sec_next_cookie(void);
u32 bt_acl_sec_gen(struct bt_acl_sec_state *st);
bool bt_acl_sec_begin_optin(struct bt_acl_sec_state *st, u32 expected,
			    u32 *gen);
void bt_acl_sec_defer_locked(struct bt_acl_sec_state *st, u8 level,
			     u8 auth_type, bool initiator);
bool bt_acl_sec_take_deferred_locked(struct bt_acl_sec_state *st,
				     u32 procedure_gen,
				     struct bt_acl_sec_deferred *deferred);
bool bt_acl_sec_take_deferred(struct bt_acl_sec_state *st, u32 procedure_gen,
			      struct bt_acl_sec_deferred *deferred);
void bt_acl_sec_note_baseline(struct bt_acl_sec_state *st);
void bt_acl_sec_note_baseline_done(struct bt_acl_sec_state *st);
void bt_acl_sec_delivery_done(struct bt_acl_sec_state *st);
void bt_acl_sec_followup_complete(struct bt_acl_sec_state *st, u32 cookie);
void bt_acl_sec_auth_accepted(struct bt_acl_sec_state *st, u32 instance,
			      u32 cookie);
bool bt_acl_sec_auth_complete(struct bt_acl_sec_state *st,
			      struct bt_acl_sec_auth_info *info);
bool bt_acl_sec_auth_expected(struct bt_acl_sec_state *st);
void bt_acl_sec_auth_failed(struct bt_acl_sec_state *st, u32 instance,
			    u32 cookie);
void bt_acl_sec_auth_clear(struct bt_acl_sec_state *st);
void bt_acl_sec_abort(struct bt_acl_sec_state *st, int err);
bool bt_acl_sec_cmd_failed(struct bt_acl_sec_state *st, u8 phase, u32 cookie,
			   int err, unsigned long *conn_flags, bool *notify);
bool bt_acl_sec_auth_encrypt(struct hci_conn *conn, int *notify_err);
bool bt_acl_sec_policy_lock(struct bt_acl_sec_state *st, unsigned long *flags);
void bt_acl_sec_policy_unlock(struct bt_acl_sec_state *st, unsigned long flags);
void bt_acl_sec_dispatch_end(struct bt_acl_sec_state *st);
bool bt_acl_sec_followup_dispatch(struct hci_conn *conn);
void bt_acl_sec_read_barrier_begin(struct bt_acl_sec_state *st);
void bt_acl_sec_read_barrier_end(struct bt_acl_sec_state *st);
void bt_acl_sec_cfm(struct bt_acl_sec_state *st, u8 status, u8 encrypt,
		    u8 key_size);
int bt_acl_sec_error(struct bt_acl_sec_state *st);

u8 bt_acl_sec_effective_level(u8 pending, u8 requested);
u8 bt_acl_sec_hci_status(int err);

int bt_acl_security_upgrade(struct hci_conn *conn);

#endif /* __ACL_SECURITY_H */
