// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import javax.obex.HeaderSet;
import javax.obex.Operation;
import javax.obex.ResponseCodes;
import javax.microedition.io.StreamConnection;

/**
 * GET continuation EOF closes the old operation and its snapshot.
 *
 * <p>The peer answers CONNECT and the initial GET with CONTINUE, then
 * answers the first final GET with CONTINUE, then disappears on sendHeaders.
 * The transport
 * failure must close the operation and the connection lifetime, not be
 * confused with a local packet refusal or an authentication failure.</p>
 */
public final class GetContinuationEofTest {

    private static int checks;
    private static int failures;

    private GetContinuationEofTest() {
    }

    public static void main(String[] args) {
        checks = 0;
        failures = 0;
        try {
            scenario();
        } catch (Throwable failure) {
            failures++;
            System.out.println("FAIL get-eof uncaught " + failure);
            failure.printStackTrace();
        }
        System.out.println("OBEX-GET-EOF-HANDOFF pass=" + (checks - failures)
                + " fail=" + failures);
        if (failures != 0) {
            System.exit(1);
        }
    }

    private static void scenario() throws Exception {
        ClientSessionImpl client = new ClientSessionImpl(
                new EofConnection(responses()), 255,
                new ObexAuthTestPrimitive());
        try {
            HeaderSet connectReply = client.connect(null);
            check("connect", connectReply.getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "connect failed");

            HeaderSet request = client.createHeaderSet();
            request.setHeader(HeaderSet.NAME, "get-eof");
            Operation operation = client.get(request);

            HeaderSet snapshot = operation.getReceivedHeaders();
            check("snapshot.before-eof",
                    "get-before-eof".equals(
                            snapshot.getHeader(HeaderSet.NAME)),
                    "snapshot header missing before the failure");

            InputStream input = operation.openInputStream();
            check("get.open", input != null, "openInputStream failed");
            HeaderSet extra = client.createHeaderSet();
            extra.setHeader(HeaderSet.DESCRIPTION, "continuation");
            boolean eof = false;
            boolean transport = false;
            try {
                operation.sendHeaders(extra);
            } catch (IOException expected) {
                eof = true;
                transport = !(expected instanceof ObexLocalException)
                        && !(expected instanceof ObexAuthException);
            }
            check("get.continuation.eof", eof && transport,
                    "eof=" + eof + " transport=" + transport);

            boolean emptyRejected = false;
            try {
                operation.sendHeaders(ObexBridge.newServerHeaderSet());
            } catch (IOException expected) {
                emptyRejected = true;
            } catch (RuntimeException unexpected) {
                emptyRejected = false;
            }
            check("get.sendHeaders.eof", emptyRejected,
                    "empty factory sendHeaders survived the EOF");

            expectHeaderIOException("snapshot.header.after-eof", snapshot,
                    HeaderSet.NAME);
            expectListIOException("snapshot.list.after-eof", snapshot);

            boolean codeFailed = false;
            try {
                operation.getResponseCode();
            } catch (IOException expected) {
                codeFailed = true;
            }
            check("get.response-code.eof", codeFailed,
                    "getResponseCode survived the EOF");
        } finally {
            client.close();
        }
    }

    private static byte[] responses() throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        byte[] connect = ObexPacket.connectResponse(ResponseCodes.OBEX_HTTP_OK,
                255, null, null).encode(255);
        out.write(connect, 0, connect.length);
        HeaderSetImpl headers = new HeaderSetImpl(HeaderSetImpl.MODE_SERVER);
        headers.setHeader(HeaderSet.NAME, "get-before-eof");
        byte[] get = ObexPacket.response(0x90, headers, null).encode(255);
        out.write(get, 0, get.length);
        byte[] continued = ObexPacket.response(0x90, null, null).encode(255);
        out.write(continued, 0, continued.length);
        return out.toByteArray();
    }

    private static void expectHeaderIOException(String name, HeaderSet set,
            int headerID) {
        try {
            set.getHeader(headerID);
            check(name, false, "getHeader returned after EOF");
        } catch (IOException expected) {
            check(name, true, expected.toString());
        }
    }

    private static void expectListIOException(String name, HeaderSet set) {
        try {
            set.getHeaderList();
            check(name, false, "getHeaderList returned after EOF");
        } catch (IOException expected) {
            check(name, true, expected.toString());
        }
    }

    private static void check(String name, boolean condition, String detail) {
        checks++;
        if (condition) {
            System.out.println("ok " + name);
        } else {
            failures++;
            System.out.println("FAIL " + name + " " + detail);
        }
    }

    private static final class EofConnection implements StreamConnection {
        private final InputStream input;
        private final OutputStream output;

        EofConnection(byte[] responses) {
            input = new ByteArrayInputStream(responses);
            output = new ByteArrayOutputStream();
        }

        public InputStream openInputStream() {
            return input;
        }

        public OutputStream openOutputStream() {
            return output;
        }

        public DataInputStream openDataInputStream() {
            return new DataInputStream(input);
        }

        public DataOutputStream openDataOutputStream() {
            return new DataOutputStream(output);
        }

        public void close() {
        }
    }
}
