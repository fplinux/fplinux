// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth;

/**
 * One exact application endpoint that owns its BCC service identity and
 * decision. RFCOMM/L2CAP accepted connections and the public GOEP session
 * wrapper implement it; notifiers and internal GOEP transports do not.
 */
public interface BccEndpoint extends BluetoothPeer {
    BccState bccState();
}
