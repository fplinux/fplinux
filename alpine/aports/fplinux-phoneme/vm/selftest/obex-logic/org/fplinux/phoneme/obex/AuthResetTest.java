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
 * RED/green regression for authentication state across DISCONNECT on one
 * transport.
 *
 * <p>First CONNECT is challenged read-only. Writes must be refused before the
 * handler. DISCONNECT ends that OBEX connection. A second CONNECT without a
 * challenge must be full-access and writes must reach the handler again.</p>
 */
public final class AuthResetTest {
    private static final String PASSWORD = "fplinux-obex";
    private static int checks;
    private static int failures;

    private AuthResetTest() {
    }

    public static int runAll() {
        checks = 0;
        failures = 0;
        try {
            sameSocketReadOnlyThenFullAccess();
            disconnectBoundary();
        } catch (Throwable failure) {
            failures++;
            System.out.println("FAIL uncaught " + failure);
            failure.printStackTrace();
        }
        System.out.println("OBEX-AUTH-RESET pass=" + (checks - failures)
                + " fail=" + failures);
        return failures;
    }

    public static void main(String[] args) {
        if (runAll() != 0) {
            System.exit(1);
        }
    }

    private static void sameSocketReadOnlyThenFullAccess() throws Exception {
        Handler handler = new Handler();
        StreamConnection[] pair = Loopback.pair();
        ObexAuthTestPrimitive primitive = new ObexAuthTestPrimitive();
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 4096,
                primitive);
        ServerSessionImpl server = new ServerSessionImpl(pair[1], 4096,
                handler, new TestAuthenticator(PASSWORD), 1L, primitive);
        server.start();
        client.setAuthenticator(new TestAuthenticator(PASSWORD));
        try {
            int first = client.connect(client.createHeaderSet())
                    .getResponseCode();
            check("first.connect.ok", first == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(first));
            check("first.challenge", handler.connectChallenges == 1,
                    "challenges=" + handler.connectChallenges);
            check("first.read-only.server", server.isReadOnly(),
                    "server readOnly=false");
            check("first.read-only.client", !client.getAuth().isReadOnly(),
                    "client readOnly=true");

            try {
                client.connect(client.createHeaderSet());
                check("first.reconnect-while-connected", false,
                        "second CONNECT accepted");
            } catch (IOException expected) {
                check("first.reconnect-while-connected", true,
                        expected.toString());
            }
            check("first.auth-preserved", server.isReadOnly(),
                    "auth state changed by rejected CONNECT");

            HeaderSet get = client.createHeaderSet();
            get.setHeader(HeaderSet.NAME, "read-only-get");
            Operation read = client.get(get);
            InputStream in = read.openInputStream();
            readAll(in);
            int getCode = read.getResponseCode();
            in.close();
            read.close();
            check("first.get.allowed", getCode == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(getCode));
            check("first.get.handler", handler.getCalls == 1,
                    "getCalls=" + handler.getCalls);

            HeaderSet put = client.createHeaderSet();
            put.setHeader(HeaderSet.NAME, "read-only-put");
            Operation putOperation = client.put(put);
            int putCode = putOperation.getResponseCode();
            putOperation.close();
            check("first.put.forbidden",
                    putCode == ResponseCodes.OBEX_HTTP_FORBIDDEN,
                    "code=0x" + Integer.toHexString(putCode));
            check("first.put.no-handler", handler.putCalls == 0,
                    "putCalls=" + handler.putCalls);

            HeaderSet delete = client.createHeaderSet();
            delete.setHeader(HeaderSet.NAME, "read-only-delete");
            int deleteCode = client.delete(delete).getResponseCode();
            check("first.delete.forbidden",
                    deleteCode == ResponseCodes.OBEX_HTTP_FORBIDDEN,
                    "code=0x" + Integer.toHexString(deleteCode));
            check("first.delete.no-handler", handler.deleteCalls == 0,
                    "deleteCalls=" + handler.deleteCalls);

            HeaderSet setPath = client.createHeaderSet();
            setPath.setHeader(HeaderSet.NAME, "read-only-dir");
            int pathCode = client.setPath(setPath, false, true).getResponseCode();
            check("first.setpath.forbidden",
                    pathCode == ResponseCodes.OBEX_HTTP_FORBIDDEN,
                    "code=0x" + Integer.toHexString(pathCode));
            check("first.setpath.no-handler", handler.setPathCalls == 0,
                    "setPathCalls=" + handler.setPathCalls);

            int disconnect = client.disconnect(null).getResponseCode();
            check("first.disconnect.ok",
                    disconnect == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(disconnect));
            waitForServerReset(server, 1500);
            check("after.disconnect.server-reset", !server.isReadOnly(),
                    "server readOnly=true after wait");
            check("after.disconnect.client-reset",
                    !client.getAuth().isReadOnly(), "client readOnly=true");
            check("after.disconnect.no-challenge",
                    !server.hasPendingAuthChallenge(),
                    "server challenge still outstanding");

            int second = client.connect(client.createHeaderSet())
                    .getResponseCode();
            check("second.connect.ok", second == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(second));
            check("second.no-new-challenge", handler.connectChallenges == 1,
                    "challenges=" + handler.connectChallenges);
            check("second.full-access", !server.isReadOnly(),
                    "server readOnly=true");

            HeaderSet secondPut = client.createHeaderSet();
            secondPut.setHeader(HeaderSet.NAME, "full-put");
            Operation secondOperation = client.put(secondPut);
            try {
                OutputStream secondOutput = secondOperation.openOutputStream();
                secondOutput.write(new byte[] { 4, 5, 6 });
                secondOutput.close();
            } catch (IOException expected) {
                check("second.put.open", false, expected.toString());
            }
            int secondPutCode = secondOperation.getResponseCode();
            secondOperation.close();
            check("second.put.ok",
                    secondPutCode == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(secondPutCode));
            check("second.put.handler", handler.putCalls == 1,
                    "putCalls=" + handler.putCalls);

            HeaderSet secondDelete = client.createHeaderSet();
            secondDelete.setHeader(HeaderSet.NAME, "full-delete");
            int secondDeleteCode = client.delete(secondDelete).getResponseCode();
            check("second.delete.ok",
                    secondDeleteCode == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(secondDeleteCode));
            check("second.delete.handler", handler.deleteCalls == 1,
                    "deleteCalls=" + handler.deleteCalls);

            HeaderSet secondPath = client.createHeaderSet();
            secondPath.setHeader(HeaderSet.NAME, "full-dir");
            int secondPathCode = client.setPath(secondPath, false, true)
                    .getResponseCode();
            check("second.setpath.ok",
                    secondPathCode == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(secondPathCode));
            check("second.setpath.handler", handler.setPathCalls == 1,
                    "setPathCalls=" + handler.setPathCalls);

            check("second.disconnect.ok",
                    client.disconnect(null).getResponseCode()
                            == ResponseCodes.OBEX_HTTP_OK, "disconnect");
        } finally {
            client.close();
            server.close();
            check("server.finished", server.awaitFinished(3000),
                    "session still active");
        }
    }

    private static void disconnectBoundary() throws Exception {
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
            int connected = client.connect(client.createHeaderSet())
                    .getResponseCode();
            check("boundary.connect", connected == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(connected));
            check("boundary.initial-read-only", server.isReadOnly(),
                    "server readOnly=false");
            long clientID = client.getConnectionID();
            check("boundary.initial-id", clientID >= 0L,
                    "id=" + clientID);
            handler.oversizeDisconnectOnce = true;

            HeaderSet challenge = client.createHeaderSet();
            challenge.createAuthenticationChallenge("Phone", false, true);
            int code = -1;
            try {
                code = client.disconnect(challenge).getResponseCode();
            } catch (IOException failure) {
                check("boundary.disconnect-exception", false,
                        failure.toString());
            }
            check("boundary.disconnect-code",
                    code == ResponseCodes.OBEX_HTTP_REQ_TOO_LARGE,
                    "code=0x" + Integer.toHexString(code));
            check("boundary.client-id-preserved",
                    client.getConnectionID() == clientID,
                    "client id changed");
            check("boundary.client-challenge-clear",
                    !client.getAuth().hasChallengeSent(),
                    "client challenge outstanding");
            check("boundary.client-read-only",
                    !client.getAuth().isReadOnly(),
                    "client readOnly=true");
            check("boundary.server-read-only", server.isReadOnly(),
                    "server readOnly=false");
            check("boundary.server-challenge",
                    !server.hasPendingAuthChallenge(),
                    "server challenge outstanding");

            System.out.println("BOUNDARY code=0x"
                    + Integer.toHexString(code) + " client_id=" + clientID
                    + " client_id_now=" + client.getConnectionID()
                    + " server_read_only=" + server.isReadOnly()
                    + " client_challenge="
                    + client.getAuth().hasChallengeSent());

            try {
                HeaderSet get = client.createHeaderSet();
                get.setHeader(HeaderSet.NAME, "boundary-get");
                Operation read = client.get(get);
                InputStream in = read.openInputStream();
                readAll(in);
                int getCode = read.getResponseCode();
                in.close();
                read.close();
                check("boundary.get-after-failure",
                        getCode == ResponseCodes.OBEX_HTTP_OK,
                        "code=0x" + Integer.toHexString(getCode));
                check("boundary.get-handler", handler.getCalls == 1,
                        "getCalls=" + handler.getCalls);
            } catch (IOException failure) {
                check("boundary.get-after-failure", false,
                        failure.toString());
            }
            try {
                HeaderSet put = client.createHeaderSet();
                put.setHeader(HeaderSet.NAME, "boundary-put");
                Operation operation = client.put(put);
                int putCode = operation.getResponseCode();
                operation.close();
                check("boundary.put-still-forbidden",
                        putCode == ResponseCodes.OBEX_HTTP_FORBIDDEN,
                        "code=0x" + Integer.toHexString(putCode));
                check("boundary.put-no-handler", handler.putCalls == 0,
                        "putCalls=" + handler.putCalls);
            } catch (IOException failure) {
                check("boundary.put-still-forbidden", false,
                        failure.toString());
            }

            int normal = client.disconnect(null).getResponseCode();
            check("boundary.normal-disconnect",
                    normal == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(normal));
            waitForServerReset(server, 1500);
            check("boundary.normal-reset", !server.isReadOnly(),
                    "server readOnly=true after normal DISCONNECT");
            check("boundary.normal-id", client.getConnectionID() == -1L,
                    "client id not cleared");

            int second = client.connect(client.createHeaderSet())
                    .getResponseCode();
            check("boundary.second-connect",
                    second == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(second));
            HeaderSet put = client.createHeaderSet();
            put.setHeader(HeaderSet.NAME, "boundary-full-put");
            Operation operation = client.put(put);
            OutputStream out = operation.openOutputStream();
            out.write(new byte[] { 9 });
            out.close();
            int putCode = operation.getResponseCode();
            operation.close();
            check("boundary.second-put",
                    putCode == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(putCode));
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
        int connectChallenges;
        int connectSuccesses;
        int putCalls;
        int getCalls;
        int deleteCalls;
        int setPathCalls;
        int disconnectCalls;
        boolean oversizeDisconnectOnce;

        public int onConnect(HeaderSet request, HeaderSet reply) {
            if (connectChallenges == 0) {
                connectChallenges++;
                reply.createAuthenticationChallenge("Phone", false, false);
                return ResponseCodes.OBEX_HTTP_UNAUTHORIZED;
            }
            connectSuccesses++;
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

        public int onGet(Operation operation) {
            getCalls++;
            try {
                OutputStream out = operation.openOutputStream();
                out.write(new byte[] { 7, 8, 9 });
                out.close();
            } catch (IOException failure) {
                return ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
            }
            return ResponseCodes.OBEX_HTTP_OK;
        }

        public int onDelete(HeaderSet request, HeaderSet reply) {
            deleteCalls++;
            return ResponseCodes.OBEX_HTTP_OK;
        }

        public int onSetPath(HeaderSet request, HeaderSet reply,
                boolean backup, boolean create) {
            setPathCalls++;
            return ResponseCodes.OBEX_HTTP_OK;
        }

        public void onDisconnect(HeaderSet request, HeaderSet reply) {
            disconnectCalls++;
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

    private static void waitForServerReset(ServerSessionImpl server,
            long timeoutMillis) {
        long deadline = System.currentTimeMillis() + timeoutMillis;
        while (server.isReadOnly() && System.currentTimeMillis() < deadline) {
            try {
                Thread.sleep(10L);
            } catch (InterruptedException ignored) {
            }
        }
    }

    private static void check(String name, boolean ok, String detail) {
        checks++;
        if (!ok) {
            failures++;
            System.out.println("FAIL " + name + " " + detail);
        }
    }
}
