// SPDX-License-Identifier: GPL-2.0-only
package javax.obex;

import java.io.IOException;
import javax.microedition.io.Connection;

/**
 * Server-side OBEX connection notifier.
 */
public interface SessionNotifier extends Connection {

    /**
     * Waits for a transport connection and assigns its request handler.
     *
     * @param handler the request handler
     * @return the connection to the client
     * @throws IOException if the transport fails
     * @throws NullPointerException if handler is null
     */
    Connection acceptAndOpen(ServerRequestHandler handler) throws IOException;

    /**
     * Waits for a transport connection and assigns its handler and
     * authenticator.
     *
     * @param handler the request handler
     * @param auth the authenticator, or null
     * @return the connection to the client
     * @throws IOException if the transport fails
     * @throws NullPointerException if handler is null
     */
    Connection acceptAndOpen(ServerRequestHandler handler, Authenticator auth)
            throws IOException;
}
