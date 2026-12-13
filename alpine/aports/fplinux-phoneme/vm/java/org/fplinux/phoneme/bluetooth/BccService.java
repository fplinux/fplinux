// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth;

/**
 * Immutable identity of one local service presented to the BCC.
 *
 * <p>The identity is the service a notifier actually published: the transport
 * direction, the adapter address, the assigned RFCOMM channel or L2CAP PSM,
 * and the UUID/name from the server URL. An SDP record update cannot move an
 * existing authorization to another endpoint because the accepted connection
 * owns the decision.</p>
 */
public final class BccService {
    /** The transport is not known, for example a hand-made test peer. */
    public static final int UNKNOWN = 0;
    public static final int RFCOMM = 1;
    public static final int L2CAP = 2;
    public static final int GOEP = 3;

    public final int transport;
    public final String uuid;
    public final String name;
    public final String localAddress;
    public final int channel;

    public BccService(int transport, String uuid, String name,
            String localAddress, int channel) {
        this.transport = transport;
        this.uuid = uuid;
        this.name = name;
        this.localAddress = localAddress;
        this.channel = channel;
    }
}
