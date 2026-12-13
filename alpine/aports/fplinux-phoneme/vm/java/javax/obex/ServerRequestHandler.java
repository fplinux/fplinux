// SPDX-License-Identifier: GPL-2.0-only
package javax.obex;

import org.fplinux.phoneme.obex.ObexBridge;

/**
 * Event listener for requests received by an OBEX server.
 */
public class ServerRequestHandler {

    private static final long NO_CONNECTION_ID = -1L;
    private static final long MAX_UNSIGNED_INT = 0xFFFFFFFFL;

    private long connectionID;

    /**
     * Creates a ServerRequestHandler.
     */
    protected ServerRequestHandler() {
        connectionID = NO_CONNECTION_ID;
    }

    /**
     * Creates a header set for use in a reply or an operation.
     *
     * @return a new header set
     */
    public final HeaderSet createHeaderSet() {
        return ObexBridge.newServerHeaderSet();
    }

    /**
     * Sets the connection ID sent in reply packets.
     *
     * @param id the connection ID, or -1 for none
     * @throws IllegalArgumentException if id is out of range
     */
    public void setConnectionID(long id) {
        if (id < NO_CONNECTION_ID || id > MAX_UNSIGNED_INT) {
            throw new IllegalArgumentException("connection ID out of range: "
                    + id);
        }
        connectionID = id;
    }

    /**
     * Returns the connection ID used by this handler.
     *
     * @return the connection ID, or -1 when none is used
     */
    public long getConnectionID() {
        return connectionID;
    }

    /**
     * Handles a CONNECT request. The default returns OBEX_HTTP_OK.
     *
     * @param request received headers
     * @param reply headers to send
     * @return the response code
     */
    public int onConnect(HeaderSet request, HeaderSet reply) {
        return ResponseCodes.OBEX_HTTP_OK;
    }

    /**
     * Handles a DISCONNECT request. The default does nothing.
     *
     * @param request received headers
     * @param reply headers to send
     */
    public void onDisconnect(HeaderSet request, HeaderSet reply) {
    }

    /**
     * Handles a PUT request. The default returns OBEX_HTTP_NOT_IMPLEMENTED.
     *
     * @param op the operation
     * @return the response code
     */
    public int onPut(Operation op) {
        return ResponseCodes.OBEX_HTTP_NOT_IMPLEMENTED;
    }

    /**
     * Handles a GET request. The default returns OBEX_HTTP_NOT_IMPLEMENTED.
     *
     * @param op the operation
     * @return the response code
     */
    public int onGet(Operation op) {
        return ResponseCodes.OBEX_HTTP_NOT_IMPLEMENTED;
    }

    /**
     * Handles a SETPATH request. The default returns
     * OBEX_HTTP_NOT_IMPLEMENTED.
     *
     * @param request received headers
     * @param reply headers to send
     * @param backup true when the client requests a backup
     * @param create true when the client requests directory creation
     * @return the response code
     */
    public int onSetPath(HeaderSet request, HeaderSet reply, boolean backup,
            boolean create) {
        return ResponseCodes.OBEX_HTTP_NOT_IMPLEMENTED;
    }

    /**
     * Handles a DELETE request. The default returns OBEX_HTTP_NOT_IMPLEMENTED.
     *
     * @param request received headers
     * @param reply headers to send
     * @return the response code
     */
    public int onDelete(HeaderSet request, HeaderSet reply) {
        return ResponseCodes.OBEX_HTTP_NOT_IMPLEMENTED;
    }

    /**
     * Called when authentication fails. The default does nothing.
     *
     * @param userName the user name from the response, or null
     */
    public void onAuthenticationFailure(byte[] userName) {
    }
}
