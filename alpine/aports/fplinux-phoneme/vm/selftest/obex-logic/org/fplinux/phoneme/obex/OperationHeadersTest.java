// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.Vector;
import javax.microedition.io.StreamConnection;
import javax.obex.HeaderSet;
import javax.obex.Operation;
import javax.obex.ResponseCodes;

/**
 * Wire regression for ordinary client Operation headers.
 *
 * <p>Responses are written to the in-memory peer before the synchronous client
 * call, so no peer thread is needed. The real request bytes are read back after
 * the client closes. GET checks delivery of two queued header sets followed by
 * an empty set, including a Target introduced by the later set; every packet
 * keeps the Connection ID unless it carries Target. PUT checks that a final
 * reply Type/Length is visible through the ContentConnection methods.</p>
 */
public final class OperationHeadersTest {

    private static final long ID = 0x11223344L;
    private static final int MAX = 255;
    private static final int TARGET_SIZE = 30;
    private static final String QUEUED_NAME = "queued-name";
    private static final String QUEUED_TYPE = "text/queued";
    private static final String QUEUED_DESCRIPTION = "queued-description";
    private static final String OBJECT_TYPE = "text/plain";
    private static final long OBJECT_LENGTH = 4321L;
    private static final byte[] PUT_BODY = {
        'p', 'u', 't', '-', 'r', 'e', 'p', 'l', 'y'
    };

    private static int checks;
    private static int failures;

    private OperationHeadersTest() {
    }

    public static int runAll() {
        checks = 0;
        failures = 0;
        try {
            getQueuedHeaders();
        } catch (Throwable failure) {
            fail("get.uncaught", failure.toString());
            failure.printStackTrace();
        }
        try {
            putResponseMetadata();
        } catch (Throwable failure) {
            fail("put.uncaught", failure.toString());
            failure.printStackTrace();
        }
        System.out.println("OBEX-OPERATION-HEADERS pass="
                + (checks - failures) + " fail=" + failures);
        return failures;
    }

    public static void main(String[] args) {
        if (runAll() != 0) {
            System.exit(1);
        }
    }

    private static void getQueuedHeaders() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        InputStream peerInput = pair[1].openInputStream();
        OutputStream peerOutput = pair[1].openOutputStream();
        writeConnectResponse(peerOutput);

        TestWire.writeResponse(peerOutput, 0x90);
        for (int i = 0; i < 8; i++) {
            TestWire.writeResponse(peerOutput, 0x90);
        }
        TestWire.writeResponse(peerOutput, ResponseCodes.OBEX_HTTP_OK,
                TestWire.headerObject(TestWire.END_OF_BODY,
                        new byte[] { (byte) 'g' }));

        ClientSessionImpl client = new ClientSessionImpl(pair[0], 4096);
        try {
            check("get.connect", client.connect(null).getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "connect failed");

            Operation operation = client.get(client.createHeaderSet());

            HeaderSet first = client.createHeaderSet();
            first.setHeader(HeaderSet.NAME, QUEUED_NAME);
            operation.sendHeaders(first);

            HeaderSet second = client.createHeaderSet();
            second.setHeader(HeaderSet.TARGET, bytes(TARGET_SIZE));
            second.setHeader(HeaderSet.TYPE, QUEUED_TYPE);
            second.setHeader(HeaderSet.DESCRIPTION, QUEUED_DESCRIPTION);
            operation.sendHeaders(second);

            operation.sendHeaders(client.createHeaderSet());

            InputStream input = operation.openInputStream();
            int body = input.read();
            check("get.body", body == 'g', "byte=" + body);
            int code = operation.getResponseCode();
            check("get.code", code == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(code));
            input.close();
            operation.close();
        } finally {
            closeQuietly(client);
        }

        Vector packets = readRequests(peerInput);
        checkGetPackets(packets);
    }

    private static void putResponseMetadata() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        InputStream peerInput = pair[1].openInputStream();
        OutputStream peerOutput = pair[1].openOutputStream();
        writeConnectResponse(peerOutput);
        TestWire.writeResponse(peerOutput, 0x90);
        Vector headers = new Vector();
        headers.addElement(TestWire.header(HeaderSet.TYPE,
                asciiZ(OBJECT_TYPE)));
        headers.addElement(TestWire.header(HeaderSet.LENGTH,
                TestWire.u32(OBJECT_LENGTH)));
        TestWire.writePacket(peerOutput, ResponseCodes.OBEX_HTTP_OK, null,
                headers);

        ClientSessionImpl client = new ClientSessionImpl(pair[0], 4096);
        try {
            check("put.connect", client.connect(null).getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "connect failed");

            HeaderSet request = client.createHeaderSet();
            request.setHeader(HeaderSet.NAME, "put-metadata");
            Operation operation = client.put(request);

            OutputStream output = operation.openOutputStream();
            output.write(PUT_BODY);
            output.close();

            check("put.type", OBJECT_TYPE.equals(operation.getType()),
                    "type=" + operation.getType());
            check("put.length", operation.getLength() == OBJECT_LENGTH,
                    "length=" + operation.getLength());
            int code = operation.getResponseCode();
            check("put.code", code == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(code));
            operation.close();
        } finally {
            closeQuietly(client);
        }

        Vector packets = readRequests(peerInput);
        checkPutPackets(packets);
    }

    private static Vector readRequests(InputStream input) throws IOException {
        Vector packets = new Vector();
        TestWire.Packet packet = TestWire.readRequest(input);
        while (packet != null) {
            packets.addElement(packet);
            packet = TestWire.readRequest(input);
        }
        return packets;
    }

    private static void checkGetPackets(Vector packets) throws IOException {
        boolean target = false;
        boolean name = false;
        boolean type = false;
        boolean description = false;
        for (int i = 0; i < packets.size(); i++) {
            TestWire.Packet packet = (TestWire.Packet) packets.elementAt(i);
            if (packet.code == 0x80) {
                continue;
            }
            if (packet.has(TestWire.TARGET)) {
                target = true;
                check("get.packet.target.connection-id",
                        !packet.has(TestWire.CONNECTION_ID),
                        "connection id with target");
                checkHeader(packet, TestWire.TARGET, bytes(TARGET_SIZE),
                        "get.packet.target");
            } else {
                checkConnectionId(packet, "get.packet.connection-id");
            }
            name |= checkHeaderIfPresent(packet, HeaderSet.NAME,
                    unicodeBytes(QUEUED_NAME), "get.packet.name");
            type |= checkHeaderIfPresent(packet, HeaderSet.TYPE,
                    asciiZ(QUEUED_TYPE), "get.packet.type");
            description |= checkHeaderIfPresent(packet, HeaderSet.DESCRIPTION,
                    unicodeBytes(QUEUED_DESCRIPTION),
                    "get.packet.description");
        }
        check("get.target.delivered", target, "target missing");
        check("get.name.delivered", name, "first set missing");
        check("get.type.delivered", type, "second set missing");
        check("get.description.delivered", description,
                "second set missing");
    }

    private static void checkPutPackets(Vector packets) throws IOException {
        boolean name = false;
        boolean body = false;
        for (int i = 0; i < packets.size(); i++) {
            TestWire.Packet packet = (TestWire.Packet) packets.elementAt(i);
            if (packet.code == 0x80) {
                continue;
            }
            checkConnectionId(packet, "put.packet.connection-id");
            name |= checkHeaderIfPresent(packet, HeaderSet.NAME,
                    unicodeBytes("put-metadata"), "put.packet.name");
            body |= checkHeaderIfPresent(packet, TestWire.END_OF_BODY, PUT_BODY,
                    "put.packet.body");
        }
        check("put.name.delivered", name, "name missing");
        check("put.body.delivered", body, "body missing");
    }

    private static boolean checkHeaderIfPresent(TestWire.Packet packet, int id,
            byte[] expected, String label) {
        TestWire.Header header = packet.header(id);
        if (header == null) {
            return false;
        }
        check(label, sameBytes(header.value, expected), "header value differs");
        return true;
    }

    private static void checkHeader(TestWire.Packet packet, int id,
            byte[] expected, String label) {
        TestWire.Header header = packet.header(id);
        check(label, header != null && sameBytes(header.value, expected),
                header == null ? "header missing" : "header value differs");
    }

    private static void checkConnectionId(TestWire.Packet packet, String label) {
        TestWire.Header header = packet.header(TestWire.CONNECTION_ID);
        check(label, header != null
                        && sameBytes(header.value, TestWire.u32(ID)),
                header == null ? "connection id missing"
                        : "connection id differs");
    }

    private static void writeConnectResponse(OutputStream output)
            throws IOException {
        TestWire.writeConnectResponse(output, ResponseCodes.OBEX_HTTP_OK,
                MAX, ID);
    }

    private static byte[] bytes(int length) {
        byte[] out = new byte[length];
        for (int i = 0; i < length; i++) {
            out[i] = (byte) (i * 7 + 3);
        }
        return out;
    }

    private static byte[] unicodeBytes(String value) {
        byte[] out = new byte[value.length() * 2 + 2];
        for (int i = 0; i < value.length(); i++) {
            char c = value.charAt(i);
            out[i * 2] = (byte) (c >> 8);
            out[i * 2 + 1] = (byte) c;
        }
        return out;
    }

    private static byte[] asciiZ(String value) {
        byte[] out = new byte[value.length() + 1];
        for (int i = 0; i < value.length(); i++) {
            out[i] = (byte) value.charAt(i);
        }
        return out;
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

    private static void closeQuietly(ClientSessionImpl client) {
        try {
            client.close();
        } catch (IOException ignored) {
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

    private static void fail(String name, String detail) {
        checks++;
        failures++;
        System.out.println("FAIL " + name + " " + detail);
    }
}
