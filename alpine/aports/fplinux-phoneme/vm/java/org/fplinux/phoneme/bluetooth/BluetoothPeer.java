// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth;

import java.io.IOException;

/**
 * Internal identity of one connected classic Bluetooth peer.
 *
 * <p>This marker is implemented only by the connected/accepted RFCOMM
 * connection, the connected/accepted classic L2CAP connection and the
 * client/accepted OBEX session wrapper. It is deliberately not implemented
 * by any notifier: a notifier is not a connection to a remote device.</p>
 *
 * <p>The address is the peer address read from the live native endpoint at
 * construction time, never a URL string. {@link #isOpen()} is the logical
 * {@code javax.microedition.io.Connection} state, so it becomes false when
 * the connection is closed even while already-opened streams keep the native
 * transport alive.</p>
 *
 * <p>This interface carries identity only. It grants no trust, link
 * authentication, encryption or service authorization.</p>
 */
public interface BluetoothPeer {
    /** Remote address as 12 uppercase hexadecimal digits. */
    String remoteAddress() throws IOException;

    /** True while the logical connection is open. */
    boolean isOpen();

    /** True when the local device accepted this connection. */
    boolean serverSide();
}
