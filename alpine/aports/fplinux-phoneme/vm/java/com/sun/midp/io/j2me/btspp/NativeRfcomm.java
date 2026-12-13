// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.btspp;

import java.io.IOException;

/** KNI bridge for numeric RFCOMM client and accepted sockets. */
final class NativeRfcomm {
    /* Must match the status values in fplinux-pm-rfcomm.c. */
    static final int ERR_INVALID = -1;
    static final int ERR_IO = -2;
    static final int ERR_TIMEOUT = -3;
    static final int ERR_CANCELLED = -4;
    static final int ERR_PEER = -5;
    static final int ERR_SECURITY = -6;
    static final int ERR_UNSUPPORTED = -7;
    static final int ERR_CLOSED = -9;
    static final int ERR_CHANNEL = -10;
    static final int ERR_NOMEM = -12;
    static final int ERR_RADIO = -15;

    private NativeRfcomm() {
    }

    static native int connect(String address, int channel, int security,
                              boolean timeouts) throws IOException;
    static native int listen(int security) throws IOException;
    static native int ensureConnectable() throws IOException;
    static native int channel(int handle) throws IOException;
    static native String localAddress() throws IOException;
    static native String peer(int handle) throws IOException;
    static native int linkState0(int handle) throws IOException;
    static native int accept(int listener) throws IOException;
    static native int transfer(int handle, byte[] data, int offset, int count,
                               boolean write) throws IOException;
    static native int available(int handle) throws IOException;
    static native void closeStream(int handle, boolean output);
    static native void close(int handle);
}
