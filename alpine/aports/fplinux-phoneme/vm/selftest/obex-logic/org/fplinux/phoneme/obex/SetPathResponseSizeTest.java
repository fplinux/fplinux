// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import java.io.IOException;
import javax.microedition.io.StreamConnection;
import javax.obex.HeaderSet;
import javax.obex.ResponseCodes;
import javax.obex.ServerRequestHandler;

/**
 * SETPATH and DELETE reply headers must be measured before they are encoded.
 *
 * <p>The 0x70 cases use a 4096-byte peer. A response of exactly 4096 bytes is
 * accepted; one more value byte and a value that cannot fit the two-byte OBEX
 * length field are refused with REQ_TOO_LARGE.</p>
 *
 * <p>The NAME and TYPE cases use the largest legal peer packet. Explicit
 * vectors cover the response boundary, a value that still fits its encoder but
 * not the header, and a value that the encoder cannot represent. Every refusal
 * is followed by a normal operation on the same session.</p>
 */
public final class SetPathResponseSizeTest {
    private static final long CONNECTION_ID = 21L;
    private static final int MAX_PACKET = 4096;
    private static final int RESPONSE_PREFIX = 3;
    private static final int HEADER_PREFIX = 3;
    private static final int BOUNDARY_VALUE =
            MAX_PACKET - RESPONSE_PREFIX - HEADER_PREFIX;
    private static final int OVERSIZE_VALUE = 0x10000 - HEADER_PREFIX;

    private static final int TEXT_MAX_PACKET = 0xFFFF;
    private static final int NAME_BOUNDARY = 32763;
    private static final int NAME_RESPONSE_OVERFLOW = 32764;
    private static final int NAME_ENCODER_OVERFLOW = 32767;
    private static final int TYPE_BOUNDARY = 65528;
    private static final int TYPE_RESPONSE_OVERFLOW = 65529;
    private static final int TYPE_VALUE_BOUNDARY = 65534;
    private static final int TYPE_ENCODER_OVERFLOW = 65535;
    private static final int SMALL_TEXT = 8;

    private static final TextVector[] NAME_VECTORS = {
        new TextVector("boundary", HeaderSet.NAME, NAME_BOUNDARY,
                ResponseCodes.OBEX_HTTP_OK, ResponseCodes.OBEX_HTTP_OK, true),
        new TextVector("response-overflow", HeaderSet.NAME,
                NAME_RESPONSE_OVERFLOW, ResponseCodes.OBEX_HTTP_OK,
                ResponseCodes.OBEX_HTTP_REQ_TOO_LARGE, false),
        new TextVector("encoder-overflow", HeaderSet.NAME,
                NAME_ENCODER_OVERFLOW, ResponseCodes.OBEX_HTTP_OK,
                ResponseCodes.OBEX_HTTP_REQ_TOO_LARGE, false),
        new TextVector("real-error", HeaderSet.NAME, SMALL_TEXT,
                ResponseCodes.OBEX_HTTP_ENTITY_TOO_LARGE,
                ResponseCodes.OBEX_HTTP_ENTITY_TOO_LARGE, false)
    };

    private static final TextVector[] TYPE_VECTORS = {
        new TextVector("boundary", HeaderSet.TYPE, TYPE_BOUNDARY,
                ResponseCodes.OBEX_HTTP_OK, ResponseCodes.OBEX_HTTP_OK, true),
        new TextVector("response-overflow", HeaderSet.TYPE,
                TYPE_RESPONSE_OVERFLOW, ResponseCodes.OBEX_HTTP_OK,
                ResponseCodes.OBEX_HTTP_REQ_TOO_LARGE, false),
        new TextVector("value-boundary", HeaderSet.TYPE,
                TYPE_VALUE_BOUNDARY, ResponseCodes.OBEX_HTTP_OK,
                ResponseCodes.OBEX_HTTP_REQ_TOO_LARGE, false),
        new TextVector("encoder-overflow", HeaderSet.TYPE,
                TYPE_ENCODER_OVERFLOW, ResponseCodes.OBEX_HTTP_OK,
                ResponseCodes.OBEX_HTTP_REQ_TOO_LARGE, false)
    };

    private static int checks;
    private static int failures;

    private SetPathResponseSizeTest() {
    }

    public static int runAll() {
        checks = 0;
        failures = 0;
        try {
            setPathSizes();
        } catch (Throwable failure) {
            failures++;
            System.out.println("FAIL setpath-size uncaught " + failure);
            failure.printStackTrace();
        }
        runScenario("setpath-name", NAME_VECTORS, false);
        runScenario("setpath-type", TYPE_VECTORS, false);
        runScenario("delete-name", NAME_VECTORS, true);
        runScenario("delete-type", TYPE_VECTORS, true);
        System.out.println("OBEX-SETPATH-SIZE pass=" + (checks - failures)
                + " fail=" + failures);
        return failures;
    }

    public static void main(String[] args) {
        if (runAll() != 0) {
            System.exit(1);
        }
    }

    private static void setPathSizes() throws Exception {
        Handler handler = new Handler();
        StreamConnection[] pair = Loopback.pair();
        ClientSessionImpl client = new ClientSessionImpl(pair[0], MAX_PACKET);
        ServerSessionImpl server = new ServerSessionImpl(pair[1], MAX_PACKET,
                handler, null, CONNECTION_ID);
        handler.replySizes = new int[] {
            BOUNDARY_VALUE, BOUNDARY_VALUE + 1, -1,
            OVERSIZE_VALUE, -1
        };
        server.start();
        try {
            int connected = client.connect(client.createHeaderSet())
                    .getResponseCode();
            check("connect.code", connected == ResponseCodes.OBEX_HTTP_OK,
                    code(connected));
            checkIds("connect", client, handler);

            HeaderSet boundaryReply = setPathReply(client, "boundary");
            int boundary = boundaryReply.getResponseCode();
            check("boundary.code", boundary == ResponseCodes.OBEX_HTTP_OK,
                    code(boundary));
            byte[] boundaryHeader = (byte[]) boundaryReply.getHeader(0x70);
            check("boundary.header",
                    boundaryHeader != null
                            && boundaryHeader.length == BOUNDARY_VALUE,
                    "header length=" + (boundaryHeader == null ? "null"
                            : String.valueOf(boundaryHeader.length)));
            check("boundary.calls", handler.setPathCalls == 1,
                    "setPathCalls=" + handler.setPathCalls);
            checkIds("boundary", client, handler);

            int plusOne = setPath(client, "plus-one");
            check("plus-one.code",
                    plusOne == ResponseCodes.OBEX_HTTP_REQ_TOO_LARGE,
                    code(plusOne));
            check("plus-one.calls", handler.setPathCalls == 2,
                    "setPathCalls=" + handler.setPathCalls);
            check("plus-one.open", !server.isClosed(),
                    "server closed after the refused response");
            checkIds("plus-one", client, handler);

            int afterPlusOne = setPath(client, "plus-one.next");
            check("plus-one.next", afterPlusOne == ResponseCodes.OBEX_HTTP_OK,
                    code(afterPlusOne));
            check("plus-one.next-calls", handler.setPathCalls == 3,
                    "setPathCalls=" + handler.setPathCalls);
            checkIds("plus-one.next", client, handler);

            int oversize = setPath(client, "oversize");
            check("oversize.code",
                    oversize == ResponseCodes.OBEX_HTTP_REQ_TOO_LARGE,
                    code(oversize));
            check("oversize.calls", handler.setPathCalls == 4,
                    "setPathCalls=" + handler.setPathCalls);
            check("oversize.open", !server.isClosed(),
                    "server closed after the oversized response");
            checkIds("oversize", client, handler);

            int afterOversize = setPath(client, "oversize.next");
            check("oversize.next", afterOversize == ResponseCodes.OBEX_HTTP_OK,
                    code(afterOversize));
            check("oversize.next-calls", handler.setPathCalls == 5,
                    "setPathCalls=" + handler.setPathCalls);
            checkIds("oversize.next", client, handler);

            int disconnected = client.disconnect(null).getResponseCode();
            check("disconnect.code",
                    disconnected == ResponseCodes.OBEX_HTTP_OK,
                    code(disconnected));
        } finally {
            client.close();
            server.close();
            server.awaitFinished(3000);
        }
    }

    private static void runScenario(String label, TextVector[] vectors,
            boolean delete) {
        try {
            textHeaderSizes(label, vectors, delete);
        } catch (Throwable failure) {
            failures++;
            System.out.println("FAIL " + label + " uncaught " + failure);
            failure.printStackTrace();
        }
    }

    private static void textHeaderSizes(String mode, TextVector[] vectors,
            boolean delete) throws Exception {
        Handler handler = new Handler();
        HeaderReply[] replies = textReplies(vectors);
        if (delete) {
            handler.deleteReplies = replies;
        } else {
            handler.setPathReplies = replies;
        }
        StreamConnection[] pair = Loopback.pair();
        ClientSessionImpl client = new ClientSessionImpl(pair[0],
                TEXT_MAX_PACKET);
        ServerSessionImpl server = new ServerSessionImpl(pair[1],
                TEXT_MAX_PACKET, handler, null, CONNECTION_ID);
        server.start();
        try {
            int connected = client.connect(client.createHeaderSet())
                    .getResponseCode();
            check(mode + ".connect",
                    connected == ResponseCodes.OBEX_HTTP_OK, code(connected));
            checkIds(mode + ".connect", client, handler);

            for (int i = 0; i < vectors.length; i++) {
                TextVector vector = vectors[i];
                String name = mode + "." + vector.label;
                HeaderSet reply = delete
                        ? deleteReply(client, name)
                        : setPathReply(client, name);
                int code = reply.getResponseCode();
                check(name + ".code", code == vector.expectedCode, code(code));
                if (vector.headerExpected) {
                    checkTextHeader(name, reply, vector);
                }
                if (vector.expectedCode != ResponseCodes.OBEX_HTTP_OK) {
                    check(name + ".open", !server.isClosed(),
                            "server closed after " + name);
                    checkIds(name, client, handler);
                }
                int next = delete
                        ? delete(client, name + ".next")
                        : setPath(client, name + ".next");
                check(name + ".next",
                        next == ResponseCodes.OBEX_HTTP_OK, code(next));
                checkIds(name + ".next", client, handler);
            }

            int disconnected = client.disconnect(null).getResponseCode();
            check(mode + ".disconnect",
                    disconnected == ResponseCodes.OBEX_HTTP_OK,
                    code(disconnected));
        } finally {
            client.close();
            server.close();
            server.awaitFinished(3000);
        }
    }

    private static HeaderReply[] textReplies(TextVector[] vectors) {
        HeaderReply[] replies = new HeaderReply[vectors.length * 2];
        for (int i = 0; i < vectors.length; i++) {
            TextVector vector = vectors[i];
            replies[i * 2] = new HeaderReply(vector.headerId, vector.length,
                    vector.handlerCode);
        }
        return replies;
    }

    private static int setPath(ClientSessionImpl client, String phase)
            throws IOException {
        return setPathReply(client, phase).getResponseCode();
    }

    private static int delete(ClientSessionImpl client, String phase)
            throws IOException {
        return deleteReply(client, phase).getResponseCode();
    }

    private static HeaderSet setPathReply(ClientSessionImpl client,
            String phase) throws IOException {
        try {
            return client.setPath(client.createHeaderSet(), false, true);
        } catch (IOException failure) {
            throw new IOException(phase + ": " + failure);
        }
    }

    private static HeaderSet deleteReply(ClientSessionImpl client,
            String phase) throws IOException {
        try {
            return client.delete(client.createHeaderSet());
        } catch (IOException failure) {
            throw new IOException(phase + ": " + failure);
        }
    }

    private static void checkTextHeader(String name, HeaderSet reply,
            TextVector vector) throws IOException {
        Object header = reply.getHeader(vector.headerId);
        String length = header instanceof String
                ? String.valueOf(((String) header).length()) : "null";
        check(name + ".header",
                header instanceof String
                        && ((String) header).length() == vector.length,
                "length=" + length);
    }

    private static void checkIds(String name, ClientSessionImpl client,
            Handler handler) {
        check(name + ".client-id",
                client.getConnectionID() == CONNECTION_ID,
                "client id=" + client.getConnectionID());
        check(name + ".handler-id",
                handler.getConnectionID() == CONNECTION_ID,
                "handler id=" + handler.getConnectionID());
    }

    private static String code(int code) {
        return "code=0x" + Integer.toHexString(code);
    }

    private static String text(int length) {
        StringBuffer out = new StringBuffer(length);
        for (int i = 0; i < length; i++) {
            out.append('a');
        }
        return out.toString();
    }

    private static final class TextVector {
        final String label;
        final int headerId;
        final int length;
        final int handlerCode;
        final int expectedCode;
        final boolean headerExpected;

        TextVector(String label, int headerId, int length, int handlerCode,
                int expectedCode, boolean headerExpected) {
            this.label = label;
            this.headerId = headerId;
            this.length = length;
            this.handlerCode = handlerCode;
            this.expectedCode = expectedCode;
            this.headerExpected = headerExpected;
        }
    }

    private static final class HeaderReply {
        final int id;
        final int length;
        final int code;

        HeaderReply(int id, int length, int code) {
            this.id = id;
            this.length = length;
            this.code = code;
        }
    }

    private static final class Handler extends ServerRequestHandler {
        int setPathCalls;
        int deleteCalls;
        int[] replySizes;
        HeaderReply[] setPathReplies;
        HeaderReply[] deleteReplies;

        public int onConnect(HeaderSet request, HeaderSet reply) {
            return ResponseCodes.OBEX_HTTP_OK;
        }

        public int onSetPath(HeaderSet request, HeaderSet reply,
                boolean backup, boolean create) {
            int index = setPathCalls++;
            if (replySizes != null && index < replySizes.length
                    && replySizes[index] >= 0) {
                reply.setHeader(0x70, new byte[replySizes[index]]);
            }
            return apply(reply, setPathReplies, index);
        }

        public int onDelete(HeaderSet request, HeaderSet reply) {
            return apply(reply, deleteReplies, deleteCalls++);
        }

        private static int apply(HeaderSet reply, HeaderReply[] replies,
                int index) {
            if (replies == null || index >= replies.length
                    || replies[index] == null) {
                return ResponseCodes.OBEX_HTTP_OK;
            }
            HeaderReply entry = replies[index];
            reply.setHeader(entry.id, text(entry.length));
            return entry.code;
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
