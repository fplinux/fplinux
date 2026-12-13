// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.btspp;

import java.io.IOException;
import java.io.InterruptedIOException;
import javax.microedition.io.Connection;
import javax.microedition.io.Connector;
import javax.microedition.io.StreamConnection;
import com.sun.j2me.security.AccessController;
import com.sun.j2me.security.InterruptedSecurityException;
import org.fplinux.phoneme.obex.ObexBridge;

/**
 * GCF bridge for {@code btgoep:}.
 *
 * <p>The existing btspp URL parser and numeric RFCOMM client remain the
 * transport authority. A client URL opens exactly one RFCOMM connection and
 * hands it to one OBEX session. A server URL creates one RFCOMM listener with
 * the typed GOEP record; accepted sessions use the existing btspp connection
 * class. No second RFCOMM stack, SDP client or URL grammar is introduced.</p>
 */
public final class BtgoepTransport {
    private static final int LOCAL_MAX = 0xFFFF;

    private BtgoepTransport() {
    }

    /**
     * Standard client/server permission name from the configured MIDP policy.
     * The policy aliases these names to the allow-by-default
     * local_connectivity group.
     */
    public static String permissionName(String name) throws IOException {
        RfcommUrl url = RfcommUrl.parse(name);
        return url.server
                ? "javax.microedition.io.Connector.obex.server"
                : "javax.microedition.io.Connector.obex.client";
    }

    /**
     * Normal Connector entry check. It uses the existing permission policy;
     * this method never adds a prompt or a deny-by-default decision. If the
     * policy asks a question, the standard InterruptedIOException mapping is
     * used. Real link authentication/encryption remains separate.
     */
    public static void checkPermission(String name) throws IOException {
        String permission = permissionName(name);
        try {
            AccessController.checkPermission(permission, "btgoep:" + name);
        } catch (InterruptedSecurityException e) {
            throw new InterruptedIOException(
                    "Interrupted while trying to ask the user permission");
        }
    }

    public static Connection open(String name, int mode, boolean timeouts)
            throws IOException {
        RfcommUrl url = RfcommUrl.parse(name);
        if (mode != Connector.READ_WRITE) {
            throw new IllegalArgumentException(
                    "btgoep requires READ_WRITE");
        }
        if (url.server) {
            return new ObexRfcommNotifier(url);
        }
        int result = NativeRfcomm.connect(url.peer, url.channel,
                url.security, timeouts);
        if (result == NativeRfcomm.ERR_NOMEM) {
            throw new OutOfMemoryError("RFCOMM connection state");
        }
        if (result <= 0) {
            throw Protocol.nativeFailure(result);
        }
        Protocol connection;
        boolean adopted = false;
        try {
            connection = new Protocol(result, false);
            adopted = true;
        } finally {
            if (!adopted) {
                NativeRfcomm.close(result);
            }
        }
        return openClientSession(connection);
    }

    /**
     * Hands one open btspp connection to the OBEX session factory. The
     * transport owns the connection until the factory returns a session; on
     * any failure, including OOM, it closes the connection exactly once and
     * preserves the original error.
     */
    static Connection openClientSession(StreamConnection connection)
            throws IOException {
        boolean handedOff = false;
        try {
            Connection session = ObexBridge.openClient(connection, LOCAL_MAX);
            handedOff = true;
            return session;
        } finally {
            if (!handedOff) {
                closeQuietly(connection);
            }
        }
    }

    private static void closeQuietly(StreamConnection connection) {
        try {
            connection.close();
        } catch (IOException ignored) {
            // Preserve the original failure.
        }
    }
}
