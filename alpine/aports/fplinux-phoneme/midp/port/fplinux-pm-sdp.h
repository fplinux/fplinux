/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_PM_SDP_H
#define FPLINUX_PM_SDP_H

#include <stdbool.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>

/* Synchronous SDP native entries wait on their own descriptor so adapter
 * readiness waits and SDP operation re-entry cannot be confused. */
#define FPLINUX_PM_SDP_WAIT_DESCRIPTOR (INT_MIN + 0x4257)

/* Close the private registry connection; BlueZ removes every record still
 * owned by its unique sender. */
void fplinux_pm_sdp_cleanup(void);

/* Register/update a complete encoded SDP attribute list for the given owner. */
bool fplinux_pm_sdp_register_record(const char *owner, const uint8_t *record,
				    size_t length, uint32_t service_classes,
				    uint32_t *handle, char *error_text,
				    size_t error_capacity);
bool fplinux_pm_sdp_update_record(const char *owner, int handle,
				  const uint8_t *record, size_t length,
				  uint32_t service_classes, char *error_text,
				  size_t error_capacity);

/* One non-blocking step of the remote SDP client slots. adapter_ready is
 * false when the local adapter disappeared or is powered off. */
void fplinux_pm_sdp_pump(bool adapter_ready);
/* True while a remote SDP client slot or retained result needs a slice. */
bool fplinux_pm_sdp_pending(void);
/* True while an asynchronous SDP result/completion can arrive. */
bool fplinux_pm_sdp_event_pending(void);
/* Release every remote SDP client slot and drop their queued events. */
void fplinux_pm_sdp_reset(void);

#endif
