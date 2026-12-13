// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import javax.obex.*;

import java.io.IOException;
import javax.microedition.io.Connector;
import javax.microedition.io.StreamConnection;

/**
 * Private client-session factory for a single GCF StreamConnection.
 *
 * This is not a public javax.obex type and is not GCF scheme registration.
 * The narrow ObexBridge in this internal package calls it for a transport
 * bridge.
 */
final class ObexClientFactory {

    private ObexClientFactory() {
    }

    static ClientSession open(StreamConnection connection, int localMax,
            int mode) throws IOException {
        if (connection == null) {
            throw new NullPointerException("connection");
        }
        if (mode != Connector.READ_WRITE) {
            throw new IllegalArgumentException("OBEX requires READ_WRITE");
        }
        if (localMax < 255 || localMax > 0xFFFF) {
            throw new IllegalArgumentException("local maximum packet size "
                    + "must be 255..65535");
        }
        /*
         * The caller owns the StreamConnection until this method returns a
         * session. ClientSessionImpl closes only streams it opened; on any
         * Throwable the caller closes the connection exactly once. This keeps
         * OOM during the second stream or session construction from leaking
         * the connection or double-closing it.
         */
        return new ClientSessionImpl(connection, localMax);
    }
}
