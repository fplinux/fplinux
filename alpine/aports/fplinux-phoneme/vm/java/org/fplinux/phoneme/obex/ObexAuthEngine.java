// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import javax.obex.*;

import java.io.IOException;
import java.util.Vector;

/**
 * Connection-bound OBEX authentication engine.
 *
 * One instance belongs to one OBEX connection. It creates IrOBEX digest
 * challenges, answers received challenges through the javax.obex Authenticator
 * callbacks, and verifies received responses with the same callbacks. It never
 * assumes success: missing passwords, unknown nonces, malformed TLVs and
 * mismatched digests fail explicitly.
 *
 * Nonce construction follows the IrOBEX 1.2 example: MD5(time-stamp ":"
 * private-key). The time-stamp is an 8-byte big-endian millisecond value plus a
 * one-byte sequence, and the private key is 16 bytes from the connection's
 * secure primitive. The request digest is MD5(nonce ":" password), where the
 * password bytes come from PasswordAuthentication unchanged.
 */
final class ObexAuthEngine {

    static final int NONCE_LENGTH = 16;
    private static final byte COLON = (byte) ':';

    private final ObexAuthPrimitive primitive;
    private final byte[] privateKey;
    private final Vector issuedChallenges;
    private long sequence;

    ObexAuthEngine(ObexAuthPrimitive primitive) throws IOException {
        if (primitive == null) {
            throw new NullPointerException("primitive");
        }
        this.primitive = primitive;
        this.privateKey = new byte[NONCE_LENGTH];
        primitive.fillRandom(privateKey);
        this.issuedChallenges = new Vector();
    }

    /** Creates the native-backed engine for one freshly accepted connection. */
    static ObexAuthEngine newConnectionEngine() throws IOException {
        return new ObexAuthEngine(new ObexAuthNative());
    }

    byte[] createChallenge(String realm, boolean userID, boolean access)
            throws IOException {
        return createChallengeAt(System.currentTimeMillis(), realm, userID,
                access);
    }

    /**
     * Creates a challenge with a caller-provided timestamp. Host tests use this
     * to compare against literal IrOBEX nonce bytes.
     */
    byte[] createChallengeAt(long timestampMillis, String realm,
            boolean userID, boolean access) throws IOException {
        byte[] nonce = createChallengeNonceAt(timestampMillis, userID);
        return ObexAuth.encodeChallenge(nonce, realm, userID, access);
    }

    /** Creates and records a nonce for an externally encoded challenge. */
    byte[] createChallengeNonce() throws IOException {
        return createChallengeNonce(false);
    }

    byte[] createChallengeNonce(boolean userID) throws IOException {
        return createChallengeNonceAt(System.currentTimeMillis(), userID);
    }

    void discardLastChallenge() {
        if (issuedChallenges.size() > 0) {
            issuedChallenges.removeElementAt(issuedChallenges.size() - 1);
        }
    }

    private byte[] createChallengeNonceAt(long timestampMillis, boolean userID)
            throws IOException {
        byte[] nonce = nextNonce(timestampMillis);
        issuedChallenges.addElement(new IssuedChallenge(nonce, userID));
        return nonce;
    }

    private byte[] nextNonce(long timestampMillis) throws IOException {
        long counter = sequence;
        sequence++;
        byte[] message = new byte[8 + 8 + 1 + NONCE_LENGTH];
        for (int i = 0; i < 8; i++) {
            message[i] = (byte) (timestampMillis >>> (56 - i * 8));
        }
        for (int i = 0; i < 8; i++) {
            message[8 + i] = (byte) (counter >>> (56 - i * 8));
        }
        message[16] = COLON;
        System.arraycopy(privateKey, 0, message, 17, NONCE_LENGTH);
        byte[] nonce = new byte[NONCE_LENGTH];
        primitive.digest(message, nonce);
        return nonce;
    }

    byte[] respondToChallenge(byte[] challenge, Authenticator authenticator)
            throws IOException {
        return respondToChallenge(challenge, authenticator, false);
    }

    /**
     * Answers one received challenge. When echoNonce is true the challenge
     * nonce is included in the response, as required to select among multiple
     * challenges; otherwise the optional response nonce is omitted.
     */
    byte[] respondToChallenge(byte[] challenge, Authenticator authenticator,
            boolean echoNonce) throws IOException {
        if (authenticator == null) {
            throw new IOException("OBEX authentication requires an "
                    + "Authenticator");
        }
        ObexAuth.Challenge decoded;
        try {
            rejectDuplicateTags(challenge);
            decoded = ObexAuth.decodeChallenge(challenge);
        } catch (IOException e) {
            throw new IOException("malformed OBEX authentication challenge: "
                    + e.getMessage());
        }
        String description = decoded.realm == null ? "" : decoded.realm;
        PasswordAuthentication credentials;
        try {
            credentials = authenticator.onAuthenticationChallenge(description,
                    decoded.userID, decoded.access);
        } catch (RuntimeException e) {
            throw new IOException("OBEX authentication callback failed: "
                    + e.getMessage());
        }
        if (credentials == null) {
            throw new IOException("OBEX authenticator returned no credentials");
        }
        byte[] userName = credentials.getUserName();
        if (decoded.userID && (userName == null || userName.length == 0)) {
            throw new IOException("OBEX challenge requires a user name");
        }
        if (userName != null && userName.length > ObexAuth.MAX_USER_ID) {
            throw new IOException("OBEX user name exceeds "
                    + ObexAuth.MAX_USER_ID + " bytes");
        }
        byte[] password = credentials.getPassword();
        if (password == null) {
            throw new IOException("OBEX authenticator returned no password");
        }
        byte[] digest = requestDigest(decoded.nonce, password);
        return ObexAuth.encodeResponse(digest, userName,
                echoNonce ? decoded.nonce : null);
    }

    /**
     * Verifies one received response against a challenge created by this
     * engine. For a server callback a mismatch returns false after calling
     * ServerRequestHandler.onAuthenticationFailure; a client without a handler
     * receives IOException. Unsolicited or malformed responses always fail.
     */
    boolean verifyResponse(byte[] response, Authenticator authenticator,
            ServerRequestHandler failureHandler) throws IOException {
        ObexAuth.Response decoded;
        try {
            rejectDuplicateTags(response);
            decoded = ObexAuth.decodeResponse(response);
        } catch (IOException e) {
            throw new IOException("malformed OBEX authentication response: "
                    + e.getMessage());
        }
        IssuedChallenge issued = takeChallenge(decoded.nonce);
        if (issued == null) {
            throw new IOException("OBEX authentication response does not "
                    + "match a pending challenge");
        }
        if (issued.userID
                && (decoded.userName == null || decoded.userName.length == 0)) {
            return fail(decoded.userName, failureHandler,
                    "OBEX authentication response is missing a user name");
        }
        if (authenticator == null) {
            throw new IOException("OBEX authentication requires an "
                    + "Authenticator");
        }
        byte[] password;
        try {
            password = authenticator.onAuthenticationResponse(decoded.userName);
        } catch (RuntimeException e) {
            throw new IOException("OBEX authentication callback failed: "
                    + e.getMessage());
        }
        if (password == null) {
            return fail(decoded.userName, failureHandler,
                    "OBEX authenticator rejected the user name");
        }
        byte[] expected = requestDigest(issued.nonce, password);
        if (!constantTimeEquals(expected, decoded.digest)) {
            return fail(decoded.userName, failureHandler,
                    "OBEX authentication digest does not match");
        }
        return true;
    }

    private boolean fail(byte[] userName, ServerRequestHandler handler,
            String message) throws IOException {
        if (handler == null) {
            throw new IOException(message);
        }
        handler.onAuthenticationFailure(userName);
        return false;
    }

    private IssuedChallenge takeChallenge(byte[] responseNonce) {
        if (issuedChallenges.size() == 0) {
            return null;
        }
        int selected = 0;
        if (responseNonce != null) {
            selected = -1;
            for (int i = 0; i < issuedChallenges.size(); i++) {
                IssuedChallenge issued =
                        (IssuedChallenge) issuedChallenges.elementAt(i);
                if (constantTimeEquals(issued.nonce, responseNonce)) {
                    selected = i;
                    break;
                }
            }
            if (selected < 0) {
                return null;
            }
        }
        Object issued = issuedChallenges.elementAt(selected);
        issuedChallenges.removeElementAt(selected);
        return (IssuedChallenge) issued;
    }

    byte[] requestDigest(byte[] nonce, byte[] password) throws IOException {
        if (nonce == null || nonce.length != NONCE_LENGTH) {
            throw new IOException("OBEX nonce must contain "
                    + NONCE_LENGTH + " bytes");
        }
        if (password == null) {
            throw new IOException("OBEX password is missing");
        }
        byte[] message = new byte[NONCE_LENGTH + 1 + password.length];
        System.arraycopy(nonce, 0, message, 0, NONCE_LENGTH);
        message[NONCE_LENGTH] = COLON;
        System.arraycopy(password, 0, message, NONCE_LENGTH + 1,
                password.length);
        byte[] digest = new byte[NONCE_LENGTH];
        primitive.digest(message, digest);
        return digest;
    }

    private static void rejectDuplicateTags(byte[] data) throws IOException {
        Vector tlvs = ObexAuth.parseTlvs(data);
        boolean[] seen = new boolean[3];
        for (int i = 0; i < tlvs.size(); i++) {
            ObexAuth.Tlv tlv = (ObexAuth.Tlv) tlvs.elementAt(i);
            if (tlv.tag >= 0 && tlv.tag <= 2) {
                if (seen[tlv.tag]) {
                    throw new IOException("duplicate authentication tag "
                            + tlv.tag);
                }
                seen[tlv.tag] = true;
            }
        }
    }

    private static boolean constantTimeEquals(byte[] left, byte[] right) {
        if (left == null || right == null || left.length != right.length) {
            return false;
        }
        int difference = 0;
        for (int i = 0; i < left.length; i++) {
            difference |= left[i] ^ right[i];
        }
        return difference == 0;
    }

    private static final class IssuedChallenge {
        final byte[] nonce;
        final boolean userID;

        IssuedChallenge(byte[] nonce, boolean userID) {
            this.nonce = new byte[nonce.length];
            System.arraycopy(nonce, 0, this.nonce, 0, nonce.length);
            this.userID = userID;
        }
    }
}
