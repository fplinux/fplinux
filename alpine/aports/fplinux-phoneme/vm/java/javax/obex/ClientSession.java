// SPDX-License-Identifier: GPL-2.0-only
package javax.obex;

import java.io.IOException;
import javax.microedition.io.Connection;

/**
 * Provides methods for OBEX client requests.
 */
public interface ClientSession extends Connection {

    /**
     * Sets the authenticator used by this connection.
     *
     * @param auth the authenticator
     * @throws NullPointerException if auth is null
     */
    void setAuthenticator(Authenticator auth);

    /**
     * Creates a header set for a request.
     *
     * @return a new header set
     */
    HeaderSet createHeaderSet();

    /**
     * Sets the connection ID used in request packets.
     *
     * @param id the connection ID, 0 to 4294967295
     * @throws IllegalArgumentException if id is out of range
     */
    void setConnectionID(long id);

    /**
     * Returns the connection ID used by this session.
     *
     * @return the connection ID, or -1 when none is used
     */
    long getConnectionID();

    /**
     * Completes an OBEX CONNECT operation.
     *
     * @param headers request headers, or null
     * @return the headers received from the server
     * @throws IOException if the transport or session state fails
     * @throws IllegalArgumentException if headers were not created by
     *         createHeaderSet()
     */
    HeaderSet connect(HeaderSet headers) throws IOException;

    /**
     * Completes an OBEX DISCONNECT operation.
     *
     * @param headers request headers, or null
     * @return the headers received from the server
     * @throws IOException if the transport or session state fails
     * @throws IllegalArgumentException if headers were not created by
     *         createHeaderSet()
     */
    HeaderSet disconnect(HeaderSet headers) throws IOException;

    /**
     * Performs an OBEX SETPATH operation.
     *
     * @param headers request headers, or null
     * @param backup true to back up one directory before applying the name
     * @param create true to create the directory when it does not exist
     * @return the headers received from the server
     * @throws IOException if the transport or session state fails
     * @throws IllegalArgumentException if headers were not created by
     *         createHeaderSet()
     */
    HeaderSet setPath(HeaderSet headers, boolean backup, boolean create)
            throws IOException;

    /**
     * Performs a PUT-DELETE operation.
     *
     * @param headers request headers, or null
     * @return the headers received from the server
     * @throws IOException if the transport or session state fails
     * @throws IllegalArgumentException if headers were not created by
     *         createHeaderSet()
     */
    HeaderSet delete(HeaderSet headers) throws IOException;

    /**
     * Starts an OBEX GET operation.
     *
     * @param headers request headers, or null
     * @return the operation used to complete the GET
     * @throws IOException if the transport or session state fails
     * @throws IllegalArgumentException if headers were not created by
     *         createHeaderSet()
     */
    Operation get(HeaderSet headers) throws IOException;

    /**
     * Starts an OBEX PUT operation.
     *
     * @param headers request headers, or null
     * @return the operation used to complete the PUT
     * @throws IOException if the transport or session state fails
     * @throws IllegalArgumentException if headers were not created by
     *         createHeaderSet()
     */
    Operation put(HeaderSet headers) throws IOException;
}
