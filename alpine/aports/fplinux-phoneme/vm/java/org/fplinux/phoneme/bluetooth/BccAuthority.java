// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth;

/**
 * Native seam for the phoneME system authorization dialog.
 *
 * <p>The call blocks the accepting Java thread until the shell resolves the
 * request, the request is cancelled, or no visible dialog exists. It never
 * writes BlueZ trust, pairing or service policy. A second native method
 * cancels exactly one token, so notifier close and VM teardown can release a
 * waiter without touching a later connection.</p>
 */
final class BccAuthority {
    /** The user approved this accepted connection. */
    static final int ALLOW = 1;
    /** The user rejected this accepted connection. */
    static final int DENY = 0;
    /** Cancelled by close, VM exit, visibility loss or an interrupt. */
    static final int CANCELLED = -1;
    /** No visible shell dialog or another local failure. Fail closed. */
    static final int UNAVAILABLE = -2;

    private BccAuthority() {
    }

    static native int request(int token, int transport, int channel,
            String serviceUuid, String serviceName, String peerAddress,
            String localAddress);

    static native void cancel(int token);
}
