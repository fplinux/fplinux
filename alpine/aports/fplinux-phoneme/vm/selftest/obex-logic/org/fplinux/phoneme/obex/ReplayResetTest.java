// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import java.io.IOException;
import javax.obex.Authenticator;
import javax.obex.PasswordAuthentication;

/** Nonce/replay checks around resetConnection(). */
public final class ReplayResetTest {
    private static final String PASSWORD = "fplinux-obex";
    private static int checks;
    private static int failures;

    private ReplayResetTest() {
    }

    public static int runAll() {
        checks = 0;
        failures = 0;
        try {
            outstandingChallengeBeforeReset();
            verifiedResponseBeforeReset();
        } catch (Throwable failure) {
            failures++;
            System.out.println("FAIL replay uncaught " + failure);
        }
        System.out.println("OBEX-AUTH-REPLAY pass=" + (checks - failures)
                + " fail=" + failures);
        return failures;
    }

    public static void main(String[] args) {
        if (runAll() != 0) {
            System.exit(1);
        }
    }

    private static void outstandingChallengeBeforeReset() throws Exception {
        ObexAuthSession auth = newAuth();
        HeaderSetImpl challenge = challengeSet();
        byte[] nonce = auth.nonceFor(challenge);
        check("outstanding.nonce", nonce != null && nonce.length == 16,
                "bad nonce");
        byte[] response = responseFor(nonce);
        auth.resetConnection();
        check("outstanding.reset-read-only", !auth.isReadOnly(),
                "readOnly survived reset");
        check("outstanding.reset-challenge", !auth.hasChallengeSent(),
                "challenge survived reset");
        expectRejected("outstanding.old-response", auth, responseFor(nonce));
    }

    private static void verifiedResponseBeforeReset() throws Exception {
        ObexAuthSession auth = newAuth();
        HeaderSetImpl challenge = challengeSet();
        byte[] nonce = auth.nonceFor(challenge);
        byte[] response = responseFor(nonce);
        HeaderSetImpl request = responseRequest(response);
        check("verified.first-accepted", auth.handleRequest(request),
                "first response rejected");
        check("verified.first-read-only", auth.isReadOnly(), "not read-only");
        auth.resetConnection();
        check("verified.reset-read-only", !auth.isReadOnly(),
                "readOnly survived reset");
        check("verified.reset-challenge", !auth.hasChallengeSent(),
                "challenge survived reset");
        expectRejected("verified.old-response", auth, response);
    }

    private static ObexAuthSession newAuth() throws IOException {
        return new ObexAuthSession(new ObexAuthTestPrimitive(),
                new TestAuthenticator(PASSWORD), null);
    }

    private static HeaderSetImpl challengeSet() throws IOException {
        HeaderSetImpl challenge = new HeaderSetImpl(HeaderSetImpl.MODE_SERVER);
        challenge.createAuthenticationChallenge("Phone", false, false);
        return challenge;
    }

    private static byte[] responseFor(byte[] nonce) throws IOException {
        byte[] digest = ObexAuthTestPrimitive.md5(concat(nonce,
                ascii(":"), ascii(PASSWORD)));
        return ObexAuth.encodeResponse(digest, null, null);
    }

    private static void expectRejected(String name, ObexAuthSession auth,
            byte[] response) throws IOException {
        try {
            auth.handleRequest(responseRequest(response));
            check(name, false, "old response accepted after reset");
        } catch (ObexAuthException expected) {
            check(name, true, "unsolicited response rejected");
        }
    }

    private static HeaderSetImpl responseRequest(byte[] response)
            throws IOException {
        ObexPacket packet = ObexPacket.connectRequest(4096, null, null);
        packet.addRawHeader(ObexHeader.AUTH_RESPONSE, response);
        HeaderSetImpl request = new HeaderSetImpl(HeaderSetImpl.MODE_SERVER);
        request.importPacket(packet);
        return request;
    }

    private static final class TestAuthenticator implements Authenticator {
        private final byte[] password;

        TestAuthenticator(String password) {
            this.password = ascii(password);
        }

        public PasswordAuthentication onAuthenticationChallenge(
                String description, boolean isUserIdRequired,
                boolean isFullAccess) {
            return new PasswordAuthentication(null, password);
        }

        public byte[] onAuthenticationResponse(byte[] userName) {
            return password;
        }
    }

    private static byte[] concat(byte[] first, byte[] second, byte[] third) {
        byte[] out = new byte[first.length + second.length + third.length];
        System.arraycopy(first, 0, out, 0, first.length);
        System.arraycopy(second, 0, out, first.length, second.length);
        System.arraycopy(third, 0, out, first.length + second.length,
                third.length);
        return out;
    }

    private static byte[] ascii(String text) {
        byte[] value = new byte[text.length()];
        for (int i = 0; i < text.length(); i++) {
            value[i] = (byte) text.charAt(i);
        }
        return value;
    }

    private static void check(String name, boolean ok, String detail) {
        checks++;
        if (!ok) {
            failures++;
            System.out.println("FAIL " + name + " " + detail);
        }
    }
}
