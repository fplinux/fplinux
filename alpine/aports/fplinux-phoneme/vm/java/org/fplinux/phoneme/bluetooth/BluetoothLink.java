// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth;

import java.io.IOException;

/**
 * Exact live-ACL view of one open application transport endpoint.
 *
 * <p>The address-only state query cannot distinguish a missing ACL from an
 * ACL with no security bits. Operations that may report success use this
 * endpoint-specific view, which the native side derives from that endpoint's
 * controller, peer and stored ACL handle.</p>
 */
public interface BluetoothLink extends BluetoothPeer {
    /** No ACL exists for this exact endpoint. */
    int LINK_ABSENT = 0;
    /** An ACL exists; the lower bits carry LINK_AUTH/LINK_ENCRYPT. */
    int LINK_PRESENT = 0x100;
    int LINK_AUTH = 0x1;
    int LINK_ENCRYPT = 0x2;
    /** The exact endpoint state could not be read. */
    int LINK_UNAVAILABLE = -1;

    /** Exact endpoint ACL state or throws when the endpoint is not readable. */
    int linkState() throws IOException;
}
