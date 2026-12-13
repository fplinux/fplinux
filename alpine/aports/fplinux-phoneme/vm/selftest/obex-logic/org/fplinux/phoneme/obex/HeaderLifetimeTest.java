// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import javax.obex.HeaderSet;
import javax.obex.Operation;
import javax.obex.ResponseCodes;
import javax.obex.ServerRequestHandler;
import javax.microedition.io.StreamConnection;

/**
 * HeaderSet lifetime and Operation.sendHeaders policy tests.
 *
 * <p>The HeaderSet contract says getHeader() and getHeaderList() throw
 * IOException after the underlying connection is closed. getResponseCode()
 * keeps an already received response. Closing an operation is not closing
 * the connection. Operation.sendHeaders() accepts both public factories,
 * including a set from another open client, and rejects received-header
 * snapshots.</p>
 */
public final class HeaderLifetimeTest {

    private static final byte[] PUT_BODY = { 1, 2, 3 };
    private static final byte[] GET_BODY = { 9, 8, 7, 6 };

    private static int checks;
    private static int failures;

    private HeaderLifetimeTest() {
    }

    public static int runAll() {
        checks = 0;
        failures = 0;
        try {
            connectionAndConnect();
        } catch (Throwable failure) {
            failures++;
            System.out.println("FAIL connect uncaught " + failure);
            failure.printStackTrace();
        }
        try {
            realPut();
        } catch (Throwable failure) {
            failures++;
            System.out.println("FAIL put uncaught " + failure);
            failure.printStackTrace();
        }
        try {
            realGet();
        } catch (Throwable failure) {
            failures++;
            System.out.println("FAIL get uncaught " + failure);
            failure.printStackTrace();
        }
        System.out.println("OBEX-HEADER-LIFETIME pass=" + (checks - failures)
                + " fail=" + failures);
        return failures;
    }

    public static void main(String[] args) {
        if (runAll() != 0) {
            System.exit(1);
        }
    }

    private static void connectionAndConnect() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        Handler handler = new Handler();
        ObexAuthTestPrimitive primitive = new ObexAuthTestPrimitive();
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 255,
                primitive);
        ServerSessionImpl server = new ServerSessionImpl(pair[1], 255,
                handler, null, 7L, primitive);
        server.start();
        try {
            HeaderSet request = client.createHeaderSet();
            request.setHeader(HeaderSet.NAME, "client-request");
            HeaderSet reply = client.connect(request);

            check("connect.reply.header",
                    "connect-reply".equals(reply.getHeader(HeaderSet.NAME)),
                    "reply header missing");
            check("connect.reply.list",
                    contains(reply.getHeaderList(), HeaderSet.NAME),
                    "reply header list missing");
            check("connect.reply.code",
                    reply.getResponseCode() == ResponseCodes.OBEX_HTTP_OK,
                    "response code missing before close");
            check("connect.request.before",
                    "client-request".equals(request.getHeader(HeaderSet.NAME)),
                    "request header missing");
            check("connect.server.request",
                    "client-request".equals(
                            handler.connectRequest.getHeader(HeaderSet.NAME)),
                    "server request header missing");
            check("connect.server.reply",
                    "connect-reply".equals(
                            handler.connectReply.getHeader(HeaderSet.NAME)),
                    "server reply header missing");

            client.close();

            expectHeaderIOException("connect.request.header.after-close",
                    request, HeaderSet.NAME);
            expectListIOException("connect.request.list.after-close", request);
            expectHeaderIOException("connect.reply.header.after-close", reply,
                    HeaderSet.NAME);
            expectListIOException("connect.reply.list.after-close", reply);
            check("connect.reply.code.after-close",
                    reply.getResponseCode() == ResponseCodes.OBEX_HTTP_OK,
                    "connection close discarded the response code");

            server.close();
            server.awaitFinished(3000);
            expectHeaderIOException("connect.server.request.after-close",
                    handler.connectRequest, HeaderSet.NAME);
            expectListIOException("connect.server.request.list.after-close",
                    handler.connectRequest);
            expectHeaderIOException("connect.server.reply.after-close",
                    handler.connectReply, HeaderSet.NAME);
            expectListIOException("connect.server.reply.list.after-close",
                    handler.connectReply);
        } finally {
            client.close();
            server.close();
            server.awaitFinished(3000);
        }
    }

    private static void realPut() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        Handler handler = new Handler();
        ObexAuthTestPrimitive primitive = new ObexAuthTestPrimitive();
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 255,
                primitive);
        ServerSessionImpl server = new ServerSessionImpl(pair[1], 255,
                handler, null, 7L, primitive);
        ClientSessionImpl otherClient = new ClientSessionImpl(
                Loopback.pair()[0], 255, primitive);
        handler.otherClientSet = otherClient.createHeaderSet();
        handler.otherClientSet.setHeader(HeaderSet.TYPE, "other-client");
        server.start();
        try {
            check("put.connect", client.connect(null).getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "connect failed");

            HeaderSet initial = client.createHeaderSet();
            initial.setHeader(HeaderSet.NAME, "put-request");
            Operation operation = client.put(initial);

            HeaderSet oversized = client.createHeaderSet();
            StringBuffer large = new StringBuffer();
            for (int i = 0; i < 300; i++) {
                large.append('x');
            }
            oversized.setHeader(HeaderSet.NAME, large.toString());
            boolean localRefusal = false;
            try {
                operation.sendHeaders(oversized);
            } catch (ObexLocalException expected) {
                localRefusal = true;
            } catch (IOException unexpected) {
                localRefusal = false;
            }
            check("put.client.sendHeaders.local-refusal", localRefusal,
                    "local packet refusal closed the operation");

            HeaderSet serverFactory = handler.createHeaderSet();
            serverFactory.setHeader(HeaderSet.DESCRIPTION,
                    "client-sent-server-factory");
            expectAccepted("put.client.sendHeaders.server-factory", operation,
                    serverFactory);

            HeaderSet otherFactory = otherClient.createHeaderSet();
            otherFactory.setHeader(HeaderSet.NAME,
                    "client-sent-other-client");
            expectAccepted("put.client.sendHeaders.other-client", operation,
                    otherFactory);

            expectIAE("put.client.sendHeaders.snapshot", operation,
                    operation.getReceivedHeaders());

            OutputStream output = operation.openOutputStream();
            output.write(PUT_BODY);
            output.close();

            int code = operation.getResponseCode();
            check("put.response", code == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(code));
            HeaderSet received = operation.getReceivedHeaders();
            check("put.received.name",
                    "put-reply".equals(received.getHeader(HeaderSet.NAME)),
                    "missing server factory header");
            check("put.received.other",
                    "other-client".equals(received.getHeader(HeaderSet.TYPE)),
                    "missing other-client header");
            check("put.server.bytes", handler.putBytes == PUT_BODY.length,
                    "bytes=" + handler.putBytes);
            check("put.server.request", handler.putReceivedExtra,
                    "server did not receive both client header factories");
            check("put.server.snapshot", handler.putSnapshotRejected,
                    "server accepted a received-header snapshot");
            check("put.server.failure", handler.putFailure == null,
                    "handler failure=" + handler.putFailure);

            operation.close();
            check("put.received.after-op-close",
                    "put-reply".equals(received.getHeader(HeaderSet.NAME)),
                    "operation close discarded the snapshot");
            check("put.code.after-op-close",
                    received.getResponseCode() == ResponseCodes.OBEX_HTTP_OK,
                    "operation close discarded the response code");

            client.close();
            expectHeaderIOException("put.received.header.after-close",
                    received, HeaderSet.NAME);
            expectListIOException("put.received.list.after-close", received);
            check("put.code.after-close",
                    received.getResponseCode() == ResponseCodes.OBEX_HTTP_OK,
                    "connection close discarded the response code");
        } finally {
            client.close();
            otherClient.close();
            server.close();
            server.awaitFinished(3000);
        }
    }

    private static void realGet() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        Handler handler = new Handler();
        ObexAuthTestPrimitive primitive = new ObexAuthTestPrimitive();
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 255,
                primitive);
        ServerSessionImpl server = new ServerSessionImpl(pair[1], 255,
                handler, null, 7L, primitive);
        ClientSessionImpl otherClient = new ClientSessionImpl(
                Loopback.pair()[0], 255, primitive);
        handler.otherClientSet = otherClient.createHeaderSet();
        handler.otherClientSet.setHeader(HeaderSet.NAME, "get-reply");
        server.start();
        try {
            check("get.connect", client.connect(null).getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "connect failed");

            HeaderSet request = client.createHeaderSet();
            request.setHeader(HeaderSet.NAME, "get-request");
            Operation operation = client.get(request);

            HeaderSet extra = handler.createHeaderSet();
            extra.setHeader(HeaderSet.DESCRIPTION,
                    "client-sent-get-factory");
            expectAccepted("get.client.sendHeaders.server-factory", operation,
                    extra);

            expectIAE("get.client.sendHeaders.snapshot", operation,
                    operation.getReceivedHeaders());

            InputStream input = operation.openInputStream();
            byte[] body = readAll(input);
            check("get.body", sameBytes(body, GET_BODY),
                    "bytes=" + body.length);
            int code = operation.getResponseCode();
            check("get.response", code == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(code));
            HeaderSet received = operation.getReceivedHeaders();
            check("get.received.name",
                    "get-reply".equals(received.getHeader(HeaderSet.NAME)),
                    "missing other-client header");
            check("get.server.snapshot", handler.getSnapshotRejected,
                    "server accepted a received-header snapshot");
            check("get.server.failure", handler.getFailure == null,
                    "handler failure=" + handler.getFailure);

            operation.close();
            check("get.received.after-op-close",
                    "get-reply".equals(received.getHeader(HeaderSet.NAME)),
                    "operation close discarded the snapshot");
            check("get.code.after-op-close",
                    received.getResponseCode() == ResponseCodes.OBEX_HTTP_OK,
                    "operation close discarded the response code");

            client.close();
            expectHeaderIOException("get.received.header.after-close",
                    received, HeaderSet.NAME);
            expectListIOException("get.received.list.after-close", received);
            check("get.code.after-close",
                    received.getResponseCode() == ResponseCodes.OBEX_HTTP_OK,
                    "connection close discarded the response code");
        } finally {
            client.close();
            otherClient.close();
            server.close();
            server.awaitFinished(3000);
        }
    }

    private static void expectHeaderIOException(String name, HeaderSet set,
            int headerID) {
        try {
            set.getHeader(headerID);
            check(name, false, "getHeader returned after close");
        } catch (IOException expected) {
            check(name, true, expected.toString());
        }
    }

    private static void expectListIOException(String name, HeaderSet set) {
        try {
            set.getHeaderList();
            check(name, false, "getHeaderList returned after close");
        } catch (IOException expected) {
            check(name, true, expected.toString());
        }
    }

    private static void expectAccepted(String name, Operation operation,
            HeaderSet headers) {
        try {
            operation.sendHeaders(headers);
            check(name, true, "");
        } catch (IllegalArgumentException unexpected) {
            check(name, false, "rejected: " + unexpected);
        } catch (IOException unexpected) {
            check(name, false, "failed: " + unexpected);
        }
    }

    private static void expectIAE(String name, Operation operation,
            HeaderSet headers) {
        try {
            operation.sendHeaders(headers);
            check(name, false, "received-header snapshot was accepted");
        } catch (IllegalArgumentException expected) {
            check(name, true, expected.toString());
        } catch (IOException unexpected) {
            check(name, false, "IOException instead of IAE: " + unexpected);
        }
    }

    private static boolean rejects(Operation operation, HeaderSet headers) {
        try {
            operation.sendHeaders(headers);
            return false;
        } catch (IllegalArgumentException expected) {
            return true;
        } catch (IOException unexpected) {
            return false;
        }
    }

    private static boolean contains(int[] values, int wanted) {
        if (values == null) {
            return false;
        }
        for (int i = 0; i < values.length; i++) {
            if (values[i] == wanted) {
                return true;
            }
        }
        return false;
    }

    private static boolean sameBytes(byte[] left, byte[] right) {
        if (left.length != right.length) {
            return false;
        }
        for (int i = 0; i < left.length; i++) {
            if (left[i] != right[i]) {
                return false;
            }
        }
        return true;
    }

    private static byte[] readAll(InputStream input) throws IOException {
        byte[] buffer = new byte[32];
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

    private static void check(String name, boolean condition, String detail) {
        checks++;
        if (condition) {
            System.out.println("ok " + name);
        } else {
            failures++;
            System.out.println("FAIL " + name + " " + detail);
        }
    }

    private static final class Handler extends ServerRequestHandler {
        HeaderSet connectRequest;
        HeaderSet connectReply;
        HeaderSet otherClientSet;
        volatile int putBytes;
        volatile boolean putReceivedExtra;
        volatile boolean putSnapshotRejected;
        volatile String putFailure;
        volatile boolean getSnapshotRejected;
        volatile String getFailure;

        public int onConnect(HeaderSet request, HeaderSet reply) {
            connectRequest = request;
            connectReply = reply;
            reply.setHeader(HeaderSet.NAME, "connect-reply");
            return ResponseCodes.OBEX_HTTP_OK;
        }

        public int onPut(Operation operation) {
            try {
                InputStream input = operation.openInputStream();
                byte[] buffer = new byte[16];
                int total = 0;
                int count;
                while ((count = input.read(buffer)) != -1) {
                    total += count;
                }
                putBytes = total;

                HeaderSet received = operation.getReceivedHeaders();
                putReceivedExtra = "client-sent-server-factory".equals(
                        received.getHeader(HeaderSet.DESCRIPTION))
                        && "client-sent-other-client".equals(
                                received.getHeader(HeaderSet.NAME));
                putSnapshotRejected = rejects(operation, received);

                HeaderSet reply = createHeaderSet();
                reply.setHeader(HeaderSet.NAME, "put-reply");
                operation.sendHeaders(reply);
                operation.sendHeaders(otherClientSet);
                return ResponseCodes.OBEX_HTTP_OK;
            } catch (IOException failure) {
                putFailure = failure.toString();
                return ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
            } catch (RuntimeException failure) {
                putFailure = failure.toString();
                return ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
            }
        }

        public int onGet(Operation operation) {
            try {
                operation.sendHeaders(otherClientSet);
                getSnapshotRejected = rejects(operation,
                        operation.getReceivedHeaders());
                OutputStream output = operation.openOutputStream();
                output.write(GET_BODY);
                output.close();
                return ResponseCodes.OBEX_HTTP_OK;
            } catch (IOException failure) {
                getFailure = failure.toString();
                return ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
            } catch (RuntimeException failure) {
                getFailure = failure.toString();
                return ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
            }
        }
    }
}
