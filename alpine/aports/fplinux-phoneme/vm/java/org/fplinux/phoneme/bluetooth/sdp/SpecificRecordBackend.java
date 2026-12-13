// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth.sdp;

import java.io.IOException;
import javax.bluetooth.RemoteDevice;

/**
 * Narrow future backend contract for one specific remote SDP record.
 *
 * <p>This is the only operation that ServiceRecord.populateRecord() needs.
 * It is intentionally not a general service-search or registration API.  A
 * future implementation must perform a real SDP attribute request against
 * the remote device; it must not fabricate a successful response, return
 * attributes for another record, or silently substitute cached values when
 * the peer cannot be reached.</p>
 *
 * <p>The record handle identifies the specific record inside the remote SDP
 * server.  The attribute IDs are sorted in ascending order and contain no
 * duplicates; the array is owned by the caller and may be inspected but not
 * modified.  Returned attribute IDs outside the request are ignored by
 * ServiceRecordImpl.  Return {@code null} or an empty result when no value
 * could be obtained.  Throw {@link IOException} when the remote device is
 * unreachable or the record no longer exists.</p>
 */
public interface SpecificRecordBackend {
    RemoteAttributes fetch(RemoteDevice host, long recordHandle,
            int[] attributeIDs) throws IOException;
}
