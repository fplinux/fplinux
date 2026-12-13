// SPDX-License-Identifier: GPL-2.0-only
package javax.obex;

import java.io.IOException;
import javax.microedition.io.ContentConnection;

/**
 * Manipulates a single OBEX PUT or GET operation.
 */
public interface Operation extends ContentConnection {

    /**
     * Sends an ABORT request and closes this operation.
     *
     * @throws IOException if the transaction has ended or a server calls this
     */
    void abort() throws IOException;

    /**
     * Returns the headers received during this operation.
     *
     * @return the received headers
     * @throws IOException if this operation is closed
     */
    HeaderSet getReceivedHeaders() throws IOException;

    /**
     * Returns the response code from the server. CONTINUE is never returned.
     *
     * @return the response code
     * @throws IOException if the transport fails, this operation is closed, or
     *         a server calls this method
     */
    int getResponseCode() throws IOException;

    /**
     * Requests that the supplied headers be sent in the next message.
     *
     * @param headers the headers to send
     * @throws IOException if this operation is closed or the transaction ended
     * @throws IllegalArgumentException if headers were not created by a
     *         session or server handler
     * @throws NullPointerException if headers is null
     */
    void sendHeaders(HeaderSet headers) throws IOException;
}
