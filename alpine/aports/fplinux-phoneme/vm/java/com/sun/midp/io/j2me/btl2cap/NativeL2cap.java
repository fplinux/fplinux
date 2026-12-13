// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.btl2cap;

import java.io.IOException;

/**
 * KNI bridge for classic BR/EDR L2CAP connection-oriented sockets.
 *
 * <p>The native side owns one endpoint-table entry per listener or accepted
 * connection and returns a monotonically allocated logical id, never a raw
 * descriptor.  Values below mirror the private transport status enum.</p>
 */
final class NativeL2cap {
    /* Must match the status values in l2cap_transport.h. */
    static final int OK = 0;
    static final int ERR_INVALID = -1;
    static final int ERR_IO = -2;
    static final int ERR_TIMEOUT = -3;
    static final int ERR_CANCELLED = -4;
    static final int ERR_PEER = -5;
    static final int ERR_SECURITY = -6;
    static final int ERR_UNSUPPORTED = -7;
    static final int ERR_CLOSED = -8;
    static final int ERR_PSM = -9;
    static final int ERR_AGAIN = -10;
    static final int ERR_PENDING = -11;
    static final int ERR_MTU = -12;
    static final int ERR_MODE = -13;
    static final int ERR_NOMEM = -14;
    static final int ERR_EOF = -15;
    static final int ERR_RADIO = -16;
    static final int ERR_NO_RESOURCES = -17;

    private NativeL2cap() {
    }

    static native int connect(String peer, int psm, int security,
                              boolean authorize, boolean master,
                              int receiveMtu, int transmitMtu,
                              boolean transmitSet, boolean timeouts)
            throws IOException;

    static native int listen(int psm, int security, boolean authorize,
                             boolean master, int receiveMtu, int transmitMtu,
                             boolean transmitSet) throws IOException;

    static native int accept(int listener) throws IOException;

    static native int psm(int listener) throws IOException;

    static native String peer(int handle) throws IOException;
    static native int linkState0(int handle) throws IOException;

    static native int receiveMtu(int handle) throws IOException;

    static native int transmitMtu(int handle) throws IOException;

    static native int send(int handle, byte[] data, int offset, int length)
            throws IOException;

    static native int receive(int handle, byte[] data, int offset, int length)
            throws IOException;

    static native boolean ready(int handle) throws IOException;

    static native void close(int handle);

    /** 1 = connectable, 0 = still pending, -1 = state, -2 = failure. */
    static native int ensureConnectable() throws IOException;
}
