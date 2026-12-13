// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import javax.microedition.io.StreamConnection;
import javax.obex.Authenticator;
import javax.obex.ClientSession;
import javax.obex.HeaderSet;
import javax.obex.Operation;
import javax.obex.PasswordAuthentication;
import javax.obex.ResponseCodes;
import javax.obex.ServerRequestHandler;

/**
 * r2 client-side read-only state tests.
 *
 * <p>The client creates its own read-only challenge, so its local
 * ObexAuthSession.readOnly becomes true after verifying the server answer.
 * A refused DISCONNECT and an invalid repeated CONNECT must preserve it; a
 * normal OK DISCONNECT must clear it. The normal OK is followed by a fresh
 * CONNECT and a write, not by polling the server's readOnly field.</p>
 */
public final class ClientReadOnlyTest {
    private static final String PASSWORD = "fplinux-obex";
    private static int checks;
    private static int failures;

    private ClientReadOnlyTest() {
    }

    public static int runAll() {
        checks = 0;
        failures = 0;
        try {
            scenario();
        } catch (Throwable failure) {
            failures++;
            System.out.println("FAIL client-readonly uncaught " + failure);
            failure.printStackTrace();
        }
        System.out.println("OBEX-CLIENT-READONLY pass=" + (checks - failures)
                + " fail=" + failures);
        return failures;
    }

    public static void main(String[] args) {
        if (runAll() != 0) {
            System.exit(1);
        }
    }

    private static void scenario() throws Exception {
        Handler handler = new Handler();
        StreamConnection[] pair = Loopback.pair();
        ObexAuthTestPrimitive primitive = new ObexAuthTestPrimitive();
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 255,
                primitive);
        ServerSessionImpl server = new ServerSessionImpl(pair[1], 255,
                handler, new TestAuthenticator(PASSWORD), 7L, primitive);
        server.start();
        client.setAuthenticator(new TestAuthenticator(PASSWORD));
        try {
            HeaderSet connect = client.createHeaderSet();
            connect.createAuthenticationChallenge("Phone", false, false);
            int connectCode = client.connect(connect).getResponseCode();
            check("connect.ok", connectCode == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(connectCode));
            check("connect.client-read-only",
                    client.getAuth().isReadOnly(),
                    "client readOnly=false after own read-only challenge");
            long clientID = client.getConnectionID();
            check("connect.client-id", clientID >= 0L, "id=" + clientID);

            handler.oversizeDisconnectOnce = true;
            HeaderSet refused = client.createHeaderSet();
            refused.createAuthenticationChallenge("Phone", false, false);
            int refusedCode = -1;
            try {
                refusedCode = client.disconnect(refused).getResponseCode();
            } catch (IOException failure) {
                check("refused.exception", false, failure.toString());
            }
            check("refused.code",
                    refusedCode == ResponseCodes.OBEX_HTTP_REQ_TOO_LARGE,
                    "code=0x" + Integer.toHexString(refusedCode));
            check("refused.client-read-only",
                    client.getAuth().isReadOnly(),
                    "client readOnly cleared by refused DISCONNECT");
            check("refused.client-id", client.getConnectionID() == clientID,
                    "client id changed");
            check("refused.challenge-clear",
                    !client.getAuth().hasChallengeSent(),
                    "client challenge outstanding");

            try {
                client.connect(client.createHeaderSet());
                check("invalid-connect.rejected", false,
                        "CONNECT accepted while connected");
            } catch (IOException expected) {
                check("invalid-connect.rejected", true,
                        expected.toString());
            }
            check("invalid-connect.read-only",
                    client.getAuth().isReadOnly(),
                    "client readOnly cleared by invalid CONNECT");

            int okCode = client.disconnect(null).getResponseCode();
            check("ok.code", okCode == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(okCode));
            check("ok.client-read-only", !client.getAuth().isReadOnly(),
                    "client readOnly survived OK DISCONNECT");

            int second = client.connect(client.createHeaderSet())
                    .getResponseCode();
            check("second.ok", second == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(second));
            HeaderSet put = client.createHeaderSet();
            put.setHeader(HeaderSet.NAME, "after-ok-put");
            Operation operation = client.put(put);
            OutputStream out = operation.openOutputStream();
            out.write(new byte[] { 4, 5, 6 });
            out.close();
            int putCode = operation.getResponseCode();
            operation.close();
            check("second.put", putCode == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(putCode));
            check("second.put-handler", handler.putCalls == 1,
                    "putCalls=" + handler.putCalls);
            client.disconnect(null);
        } finally {
            client.close();
            server.close();
            server.awaitFinished(3000);
        }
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

    private static final class Handler extends ServerRequestHandler {
        int putCalls;
        boolean oversizeDisconnectOnce;

        public int onConnect(HeaderSet request, HeaderSet reply) {
            return ResponseCodes.OBEX_HTTP_OK;
        }

        public int onPut(Operation operation) {
            putCalls++;
            try {
                readAll(operation.openInputStream());
                operation.close();
            } catch (IOException failure) {
                return ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
            }
            return ResponseCodes.OBEX_HTTP_OK;
        }

        public void onDisconnect(HeaderSet request, HeaderSet reply) {
            if (oversizeDisconnectOnce) {
                oversizeDisconnectOnce = false;
                StringBuffer text = new StringBuffer(110);
                for (int i = 0; i < 110; i++) {
                    text.append('d');
                }
                reply.setHeader(HeaderSet.DESCRIPTION, text.toString());
            }
        }
    }

    private static byte[] readAll(InputStream input) throws IOException {
        byte[] buffer = new byte[256];
        byte[] result = new byte[0];
        int count;
        while ((count = input.read(buffer)) != -1) {
            byte[] grown = new byte[result.length + count];
            System.arraycopy(result, 0, grown, 0, result.length);
            System.arraycopy(buffer, 0, grown, result.length, count);
            result = grown;
        }
        return result;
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
