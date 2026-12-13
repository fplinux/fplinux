// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import java.io.IOException;
import javax.obex.Authenticator;
import javax.obex.PasswordAuthentication;
import javax.obex.ResponseCodes;

/** Replay permission must be active before reset and must not survive it. */
public final class RepeatResetTest {
    private static final String PASSWORD = "fplinux-obex";
    private static int checks;
    private static int failures;

    private RepeatResetTest() {
    }

    public static int runAll() {
        checks = 0;
        failures = 0;
        try {
            scenario();
        } catch (Throwable failure) {
            failures++;
            System.out.println("FAIL repeat uncaught " + failure);
        }
        System.out.println("OBEX-REPEAT-RESET pass=" + (checks - failures)
                + " fail=" + failures);
        return failures;
    }

    public static void main(String[] args) {
        if (runAll() != 0) {
            System.exit(1);
        }
    }

    private static void scenario() throws Exception {
        ObexAuthSession auth = new ObexAuthSession(
                new ObexAuthTestPrimitive(), new TestAuthenticator(PASSWORD),
                null);
        HeaderSetImpl challenge = new HeaderSetImpl(HeaderSetImpl.MODE_CLIENT);
        challenge.createAuthenticationChallenge("Phone", false, false);
        byte[] nonce = auth.nonceFor(challenge);
        check("nonce", nonce != null && nonce.length == 16, "bad nonce");
        byte[] response = responseFor(nonce);
        HeaderSetImpl reply = responseReply(response);
        auth.handleReply(reply);
        check("verified-read-only", auth.isReadOnly(), "not read-only");
        check("verified-challenge-cleared", !auth.hasChallengeSent(),
                "challenge outstanding");

        auth.allowRepeatedResponseFromLastReply();
        check("repeat-allowed-before-reset",
                auth.handleRequest(responseRequest(response)),
                "repeat permission was not active");

        auth.allowRepeatedResponseFromLastReply();
        auth.resetConnection();
        check("reset-read-only", !auth.isReadOnly(),
                "readOnly survived reset");
        check("reset-challenge", !auth.hasChallengeSent(),
                "challenge survived reset");
        try {
            auth.handleRequest(responseRequest(response));
            check("repeat-after-reset", false,
                    "old response accepted after reset");
        } catch (ObexAuthException expected) {
            check("repeat-after-reset", true,
                    "old response rejected after reset");
        }
    }

    private static HeaderSetImpl responseReply(byte[] response)
            throws IOException {
        ObexPacket packet = ObexPacket.response(ResponseCodes.OBEX_HTTP_OK,
                null, null);
        packet.addRawHeader(ObexHeader.AUTH_RESPONSE, response);
        HeaderSetImpl reply = new HeaderSetImpl(HeaderSetImpl.MODE_REPLY);
        reply.importPacket(packet);
        return reply;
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

    private static byte[] responseFor(byte[] nonce) throws IOException {
        byte[] digest = ObexAuthTestPrimitive.md5(concat(nonce,
                ascii(":"), ascii(PASSWORD)));
        return ObexAuth.encodeResponse(digest, null, null);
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
