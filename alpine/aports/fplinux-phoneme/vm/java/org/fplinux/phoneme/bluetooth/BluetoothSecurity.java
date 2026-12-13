// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth;

import java.io.IOException;

/**
 * An open {@link BluetoothLink} whose live native endpoint can request an ACL
 * security upgrade. Classic L2CAP and RFCOMM endpoints implement it; an OBEX
 * session forwards the handle of its underlying transport.
 */
public interface BluetoothSecurity extends BluetoothLink {
    /** Logical native endpoint id while the connection is open. */
    int securityHandle() throws IOException;
}
