// SPDX-License-Identifier: GPL-2.0-only
package javax.obex;

import java.io.IOException;

/**
 * Defines the methods that set and get OBEX header values.
 */
public interface HeaderSet {

    /** OBEX Count header. */
    int COUNT = 0xC0;

    /** OBEX Name header. */
    int NAME = 0x01;

    /** OBEX Type header. */
    int TYPE = 0x42;

    /** OBEX Length header. */
    int LENGTH = 0xC3;

    /** OBEX Time header using ISO 8601 representation. */
    int TIME_ISO_8601 = 0x44;

    /** OBEX Time header using the four-byte representation. */
    int TIME_4_BYTE = 0xC4;

    /** OBEX Description header. */
    int DESCRIPTION = 0x05;

    /** OBEX Target header. */
    int TARGET = 0x46;

    /** OBEX HTTP header. */
    int HTTP = 0x47;

    /** OBEX Who header. */
    int WHO = 0x4A;

    /** OBEX Object Class header. */
    int OBJECT_CLASS = 0x4F;

    /** OBEX Application Parameter header. */
    int APPLICATION_PARAMETER = 0x4C;

    /**
     * Sets a header value. Passing null removes the header.
     *
     * @param headerID the header identifier
     * @param headerValue the value with the type required for headerID
     * @throws IllegalArgumentException if the identifier or value type is
     *         invalid
     */
    void setHeader(int headerID, Object headerValue);

    /**
     * Returns a header value.
     *
     * @param headerID the header identifier
     * @return the value, or null when the header is absent
     * @throws IllegalArgumentException if the identifier is invalid
     * @throws IOException if the connection has been closed
     */
    Object getHeader(int headerID) throws IOException;

    /**
     * Returns the identifiers of all headers that can be retrieved.
     *
     * @return the header identifiers, or null when no headers are present
     * @throws IOException if the connection has been closed
     */
    int[] getHeaderList() throws IOException;

    /**
     * Sets an authentication challenge header from the supplied parameters.
     *
     * @param realm a description of the password to use, or null
     * @param userID true when a user ID is required
     * @param access true for full access, false for read-only access
     */
    void createAuthenticationChallenge(String realm, boolean userID,
            boolean access);

    /**
     * Returns the response code received from the server.
     *
     * @return the response code
     * @throws IOException if this set belongs to a client request or a server
     *         handler, or if no response code is available
     */
    int getResponseCode() throws IOException;
}
