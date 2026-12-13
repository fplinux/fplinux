package org.fplinux.phoneme.obex;

import javax.obex.*;

import java.io.IOException;

/**
 * One session's authentication state around the connection-bound engine.
 *
 * The session owns one instance. It queues the optional response to a peer
 * challenge, tracks one outgoing challenge awaiting a response, retains a
 * failed required-authentication state, and never reports success for an
 * unsolicited, malformed or mismatched response.
 */
final class ObexAuthSession {

    private final ObexAuthPrimitive primitive;
    private final ServerRequestHandler failureHandler;
    private ObexAuthEngine engine;
    private Authenticator authenticator;
    private boolean challengeSent;
    private boolean authRequired;
    private boolean previousAuthRequired;
    private boolean challengePrepared;
    private boolean challengeFullAccess;
    private boolean challengeConfigured;
    private String challengeRealm;
    private boolean challengeUserID;
    private boolean readOnly;
    private byte[] outstandingNonce;
    private byte[] lastAnsweredChallenge;
    private byte[] lastVerifiedResponse;
    private boolean repeatAllowed;
    private boolean verifiedInLastReply;
    private boolean replyHeld;
    private boolean replyDeferred;
    private byte[] replyResponse;

    ObexAuthSession(ObexAuthPrimitive primitive, Authenticator authenticator,
            ServerRequestHandler failureHandler) throws IOException {
        this.primitive = primitive;
        this.authenticator = authenticator;
        this.failureHandler = failureHandler;
    }

    void setAuthenticator(Authenticator auth) {
        authenticator = auth;
    }
    /**
     * Clears authentication state at an OBEX connection boundary.
     *
     * <p>One transport can carry independent CONNECT/DISCONNECT cycles. A
     * read-only challenge, an outstanding challenge, a verified response and
     * its nonce belong to one connection and must not authorize the next one.
     * The Authenticator and the secure primitive remain session-owned.</p>
     */
    void resetConnection() {
        engine = null;
        challengeSent = false;
        authRequired = false;
        previousAuthRequired = false;
        challengePrepared = false;
        challengeFullAccess = false;
        challengeConfigured = false;
        challengeRealm = null;
        challengeUserID = false;
        readOnly = false;
        outstandingNonce = null;
        lastAnsweredChallenge = null;
        lastVerifiedResponse = null;
        repeatAllowed = false;
        verifiedInLastReply = false;
        replyHeld = false;
        replyDeferred = false;
        replyResponse = null;
    }

    boolean hasChallengeSent() {
        return challengeSent;
    }

    boolean isReadOnly() {
        return readOnly;
    }

    /**
     * Supplies a nonce when an outgoing HeaderSet contains an application
     * challenge. Only one outgoing challenge may be outstanding per session.
     */
    byte[] nonceFor(HeaderSetImpl headers) throws IOException {
        if (headers == null || !headers.hasPendingAuthenticationChallenge()) {
            return null;
        }
        if (authenticator == null) {
            throw new ObexAuthException("OBEX authentication challenge "
                    + "requires an Authenticator");
        }
        if (challengeSent) {
            throw new ObexAuthException("OBEX authentication challenge is "
                    + "already outstanding");
        }
        byte[] nonce = engine().createChallengeNonce(
                headers.isAuthenticationUserIdRequired());
        previousAuthRequired = authRequired;
        challengeSent = true;
        authRequired = true;
        challengePrepared = true;
        challengeConfigured = true;
        challengeFullAccess = headers.isAuthenticationFullAccess();
        challengeRealm = headers.getAuthenticationRealm();
        challengeUserID = headers.isAuthenticationUserIdRequired();
        outstandingNonce = nonce;
        return nonce;
    }

    void allowRepeatedResponseFromLastReply() {
        if (verifiedInLastReply && lastVerifiedResponse != null) {
            repeatAllowed = true;
        }
    }

    void clearRepeatScope() {
        repeatAllowed = false;
        verifiedInLastReply = false;
        lastVerifiedResponse = null;
    }

    /** Marks the prepared challenge as accepted by a successful packet send. */
    void commitChallenge() {
        challengePrepared = false;
    }

    /** Rolls back a challenge whose packet was not accepted locally. */
    void rollbackChallenge() {
        if (!challengePrepared) {
            return;
        }
        challengePrepared = false;
        challengeSent = false;
        authRequired = previousAuthRequired;
        challengeConfigured = false;
        outstandingNonce = null;
        engineDiscard();
    }

    /**
     * Ends the outgoing challenge that failed during an operation. It never
     * grants access and never invents a new authentication requirement when
     * there was no outgoing challenge, such as an unsolicited Auth Response.
     * A failed challenge already leaves authRequired set through verification
     * or through the challenge that was sent; that requirement is preserved.
     */
    void failChallenge() {
        if (!challengeConfigured) {
            return;
        }
        engineDiscard();
        challengeSent = false;
        challengePrepared = false;
        challengeConfigured = false;
        outstandingNonce = null;
        authRequired = true;
        repeatAllowed = false;
        verifiedInLastReply = false;
        lastVerifiedResponse = null;
    }

    /**
     * Handles an incoming request on the server side. Returns false after a
     * failed response or while required authentication is still unsatisfied;
     * the caller sends Unauthorized and does not invoke the application
     * callback.
     */
    boolean handleRequest(HeaderSetImpl request) throws IOException {
        byte[] challenge = request.getReceivedAuthChallenge();
        byte[] response = request.getReceivedAuthResponse();
        if (!replyDeferred) {
            replyResponse = null;
        }
        if (challenge != null) {
            byte[] answer = answerChallenge(challenge);
            if (answer != null || !replyDeferred) {
                replyResponse = answer;
            }
        }
        if (response != null) {
            if (!isRepeatedValidatedResponse(response)
                    && !verifyResponse(response)) {
                return false;
            }
        } else if (challengeSent || authRequired) {
            return false;
        }
        return true;
    }

    /** Reissues a fresh challenge after a failed or missing response. */
    byte[] reissueChallenge() throws IOException {
        if (!challengeConfigured) {
            return null;
        }
        engineDiscard();
        byte[] nonce = engine().createChallengeNonce(challengeUserID);
        outstandingNonce = nonce;
        previousAuthRequired = true;
        challengeSent = true;
        authRequired = true;
        challengePrepared = true;
        return ObexAuth.encodeChallenge(nonce, challengeRealm,
                challengeUserID, challengeFullAccess);
    }

    void holdReplyResponse() {
        replyHeld = true;
        replyDeferred = true;
    }

    void releaseReplyResponse() {
        replyHeld = false;
    }

    void dropReplyResponse() {
        replyHeld = false;
        replyDeferred = false;
        replyResponse = null;
    }

    boolean isReplyHeld() {
        return replyHeld;
    }

    int pendingReplyAuthLength() {
        return replyResponse == null ? 0 : 3 + replyResponse.length;
    }

    /** Returns and clears the response to a peer challenge for the reply. */
    byte[] takeReplyResponse() {
        byte[] response = replyResponse;
        replyResponse = null;
        replyDeferred = false;
        return response;
    }

    /**
     * Handles a reply on the client side. Returns a response TLV that must be
     * attached to the retried request when the peer challenged us.
     */
    byte[] handleReply(HeaderSetImpl reply) throws IOException {
        byte[] challenge = reply.getReceivedAuthChallenge();
        byte[] response = reply.getReceivedAuthResponse();
        verifiedInLastReply = false;
        if (response != null && !isRepeatedValidatedResponse(response)) {
            verifyResponse(response);
            verifiedInLastReply = true;
        }
        if (challenge != null) {
            return answerChallenge(challenge);
        }
        if (challengeSent || authRequired) {
            throw new ObexAuthException("OBEX authentication response is "
                    + "missing");
        }
        return null;
    }

    /** Handles an unsolicited response without a reply challenge. */
    void rejectUnsolicited(HeaderSetImpl reply) throws IOException {
        if (reply.getReceivedAuthResponse() != null) {
            throw new ObexAuthException("OBEX authentication response without "
                    + "a challenge");
        }
    }

    private ObexAuthEngine engine() throws IOException {
        if (engine == null) {
            engine = new ObexAuthEngine(primitive);
        }
        return engine;
    }

    private void engineDiscard() {
        if (engine != null) {
            engine.discardLastChallenge();
        }
    }

    private byte[] answerChallenge(byte[] challenge) throws IOException {
        if (authenticator == null) {
            throw new ObexAuthException("OBEX authentication requires an "
                    + "Authenticator");
        }
        if (lastAnsweredChallenge != null
                && constantTimeEquals(lastAnsweredChallenge, challenge)) {
            return null;
        }
        try {
            byte[] response = engine().respondToChallenge(challenge,
                    authenticator, true);
            lastAnsweredChallenge = new byte[challenge.length];
            System.arraycopy(challenge, 0, lastAnsweredChallenge, 0,
                    challenge.length);
            return response;
        } catch (IOException e) {
            throw new ObexAuthException(e.getMessage());
        }
    }

    private boolean verifyResponse(byte[] response) throws IOException {
        if (!challengeSent) {
            throw new ObexAuthException("unsolicited OBEX authentication "
                    + "response");
        }
        boolean ok;
        try {
            ok = engine().verifyResponse(response, authenticator,
                    failureHandler);
        } catch (IOException e) {
            challengeSent = false;
            authRequired = true;
            throw new ObexAuthException(e.getMessage());
        }
        challengeSent = false;
        challengePrepared = false;
        if (ok) {
            repeatAllowed = false;
            lastVerifiedResponse = new byte[response.length];
            System.arraycopy(response, 0, lastVerifiedResponse, 0,
                    response.length);
            authRequired = false;
            challengeConfigured = false;
            outstandingNonce = null;
            readOnly = !challengeFullAccess;
        } else {
            authRequired = true;
            repeatAllowed = false;
            lastVerifiedResponse = null;
        }
        return ok;
    }

    private boolean isRepeatedValidatedResponse(byte[] response) {
        if (!repeatAllowed) {
            return false;
        }
        repeatAllowed = false;
        return !challengeSent && !authRequired
                && lastVerifiedResponse != null
                && constantTimeEquals(lastVerifiedResponse, response);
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
}
