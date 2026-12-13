// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import java.io.IOException;
import javax.microedition.io.StreamConnection;
import javax.microedition.io.StreamConnectionNotifier;
import javax.obex.ClientSession;
import javax.obex.HeaderSet;
import javax.obex.ServerRequestHandler;
import javax.obex.SessionNotifier;
import org.fplinux.phoneme.bluetooth.BccService;

/**
 * Narrow product-side factory for the public javax.obex API.
 *
 * <p>The eight public javax.obex types stay unchanged and the concrete
 * implementations stay in this internal package. Only a transport bridge
 * needs these operations: the public API itself never names this class.</p>
 */
public final class ObexBridge {
    private ObexBridge() {
    }

    /**
     * A server header set for the public {@link ServerRequestHandler} method.
     */
    public static HeaderSet newServerHeaderSet() {
        return new HeaderSetImpl(HeaderSetImpl.MODE_SERVER, null, true);
    }

    /**
     * Wraps one established transport. The session owns the connection and
     * closes it from {@link ClientSession#close()}.
     */
    public static ClientSession openClient(StreamConnection connection,
            int localMax) throws IOException {
        return ObexClientFactory.open(connection, localMax,
                javax.microedition.io.Connector.READ_WRITE);
    }

    /**
     * Wraps one listening transport. The notifier owns only the listener;
     * accepted sessions own their own connections.
     */
    public static SessionNotifier openNotifier(
            StreamConnectionNotifier notifier, int localMax) {
        return new SessionNotifierImpl(notifier, localMax);
    }

    /**
     * Wraps one listening transport whose accepted public sessions need a BCC
     * decision before their session thread starts.
     */
    public static SessionNotifier openNotifier(
            StreamConnectionNotifier notifier, int localMax,
            BccService service, boolean authorize) {
        return new SessionNotifierImpl(notifier, localMax,
                new ObexAuthNative(), service, authorize);
    }
}
