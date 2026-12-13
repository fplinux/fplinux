// SPDX-License-Identifier: GPL-2.0-only
package javax.obex;

/**
 * Provides a way to respond to OBEX authentication challenges and responses.
 */
public interface Authenticator {

    /**
     * Called when an authentication challenge header is received.
     *
     * @param description the description of the required password; an empty
     *        string when no description was provided or it could not be decoded
     * @param isUserIdRequired true when a user ID is required
     * @param isFullAccess true when full access is granted, false for read-only
     * @return the user name and password for the challenge
     */
    PasswordAuthentication onAuthenticationChallenge(String description,
            boolean isUserIdRequired, boolean isFullAccess);

    /**
     * Called when an authentication response header is received.
     *
     * @param userName the user name from the response, or null
     * @return the correct password, or null when authentication must fail
     */
    byte[] onAuthenticationResponse(byte[] userName);
}
