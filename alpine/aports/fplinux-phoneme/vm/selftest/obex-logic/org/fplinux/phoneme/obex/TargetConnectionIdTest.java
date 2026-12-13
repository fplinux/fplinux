// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import javax.microedition.io.StreamConnection;
import javax.obex.HeaderSet;
import javax.obex.Operation;
import javax.obex.ResponseCodes;

/**
 * RED/green regression for Target and Connection ID on the wire.
 *
 * <p>Only the packet that carries a Target header omits the established
 * Connection ID. Later packets of the same request and later repeated
 * sendHeaders() calls keep it, for GET and PUT alike.</p>
 */
public final class TargetConnectionIdTest {
    private static final long ID = 0x11223344L;
    private static final int MAX = 255;
    private static final int TARGET_SIZE = 50;
    private static final int NAME_SIZE = 100;

    private static int checks;
    private static int failures;

    private TargetConnectionIdTest() {
    }

    public static int runAll() {
        checks = 0;
        failures = 0;
        try {
            scenario();
            boundaryScenario();
        } catch (Throwable failure) {
            failures++;
            System.out.println("FAIL target-cid uncaught " + failure);
            failure.printStackTrace();
        }
        System.out.println("OBEX-TARGET-CID pass=" + (checks - failures)
                + " fail=" + failures);
        return failures;
    }

    public static void main(String[] args) {
        if (runAll() != 0) {
            System.exit(1);
        }
    }

    private static void scenario() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        Peer peer = new Peer(pair[1].openInputStream(),
                pair[1].openOutputStream());
        Thread thread = new Thread(peer, "target-cid-peer");
        thread.start();
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 4096);
        try {
            int connected = client.connect(null).getResponseCode();
            check("connect", connected == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(connected));
            check("connection-id", client.getConnectionID() == ID,
                    "id=" + client.getConnectionID());

            HeaderSet get = client.createHeaderSet();
            get.setHeader(HeaderSet.TARGET, bytes(TARGET_SIZE));
            get.setHeader(HeaderSet.NAME, text(NAME_SIZE));
            Operation operation = client.get(get);
            InputStream input = operation.openInputStream();

            HeaderSet getTarget = client.createHeaderSet();
            getTarget.setHeader(HeaderSet.TARGET, bytes(10));
            getTarget.setHeader(HeaderSet.NAME, "repeat-target");
            operation.sendHeaders(getTarget);

            HeaderSet getRepeat = client.createHeaderSet();
            getRepeat.setHeader(HeaderSet.NAME, "repeat-plain");
            operation.sendHeaders(getRepeat);

            int first = input.read();
            check("get.body.read", first == 'z',
                    "byte=" + first);
            int getCode = operation.getResponseCode();
            check("get.code", getCode == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(getCode));
            input.close();
            operation.close();

            HeaderSet put = client.createHeaderSet();
            put.setHeader(HeaderSet.TARGET, bytes(TARGET_SIZE));
            put.setHeader(HeaderSet.NAME, text(NAME_SIZE));
            Operation putOperation = client.put(put);

            HeaderSet putTarget = client.createHeaderSet();
            putTarget.setHeader(HeaderSet.TARGET, bytes(10));
            putTarget.setHeader(HeaderSet.NAME, "repeat-target");
            putOperation.sendHeaders(putTarget);

            HeaderSet putRepeat = client.createHeaderSet();
            putRepeat.setHeader(HeaderSet.NAME, "repeat-plain");
            putOperation.sendHeaders(putRepeat);

            OutputStream output = putOperation.openOutputStream();
            output.write(bytes(600));
            output.close();
            int putCode = putOperation.getResponseCode();
            check("put.code", putCode == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(putCode));
            putOperation.close();
        } finally {
            client.close();
            if (!await(thread)) {
                check("peer.finished", false, "peer thread still alive");
            }
            if (peer.failure != null) {
                check("peer.failure", false, peer.failure.toString());
            }
            checks += peer.checks;
            failures += peer.failures;
        }
    }

    private static boolean await(Thread thread) {
        long deadline = System.currentTimeMillis() + 5000L;
        while (thread.isAlive() && System.currentTimeMillis() < deadline) {
            try {
                Thread.sleep(10L);
            } catch (InterruptedException ignored) {
            }
        }
        return !thread.isAlive();
    }

    private static void boundaryScenario() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        BoundaryPeer peer = new BoundaryPeer(pair[1].openInputStream(),
                pair[1].openOutputStream());
        Thread thread = new Thread(peer, "target-boundary-peer");
        thread.start();
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 4096);
        try {
            int connected = client.connect(null).getResponseCode();
            check("boundary.connect", connected == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(connected));
            check("boundary.connection-id", client.getConnectionID() == ID,
                    "id=" + client.getConnectionID());

            HeaderSet get = client.createHeaderSet();
            get.setHeader(HeaderSet.TARGET, bytes(MAX - 6));
            get.setHeader(HeaderSet.NAME, "b");
            Operation operation = client.get(get);
            InputStream input = operation.openInputStream();
            int body = input.read();
            check("boundary.get.body", body == 'y', "byte=" + body);
            int code = operation.getResponseCode();
            check("boundary.get.code", code == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(code));
            input.close();
            operation.close();
        } finally {
            client.close();
            if (!await(thread)) {
                check("boundary.peer.finished", false,
                        "peer thread still alive");
            }
            if (peer.failure != null) {
                check("boundary.peer.failure", false,
                        peer.failure.toString());
            }
            checks += peer.checks;
            failures += peer.failures;
        }
    }

    private static String text(int length) {
        StringBuffer out = new StringBuffer(length);
        for (int i = 0; i < length; i++) {
            out.append((char) ('a' + i % 26));
        }
        return out.toString();
    }

    private static byte[] bytes(int length) {
        byte[] out = new byte[length];
        for (int i = 0; i < length; i++) {
            out[i] = (byte) (i * 7 + 3);
        }
        return out;
    }

    private static final class Peer implements Runnable {
        private final InputStream input;
        private final OutputStream output;
        volatile Throwable failure;
        int checks;
        int failures;

        Peer(InputStream input, OutputStream output) {
            this.input = input;
            this.output = output;
        }

        public void run() {
            try {
                script();
            } catch (Throwable thrown) {
                failure = thrown;
            }
        }

        private void script() throws IOException {
            expect(0x80, "connect");
            TestWire.writeConnectResponse(output,
                    ResponseCodes.OBEX_HTTP_OK, MAX, ID);

            expectTargetOnly(0x03, "get.headers.target");
            TestWire.writeResponse(output, 0x90);
            expectPlainWithId(0x03, "get.headers.rest");
            TestWire.writeResponse(output, 0x90);

            expectPlainWithId(0x83, "get.final");
            TestWire.writeResponse(output, 0x90);

            expectTargetOnly(0x83, "get.sendheaders.target");
            TestWire.writeResponse(output, 0x90);
            expectPlainWithId(0x83, "get.sendheaders.repeat");
            TestWire.writeResponse(output, ResponseCodes.OBEX_HTTP_OK,
                    TestWire.headerObject(TestWire.END_OF_BODY,
                            new byte[] { (byte) 'z' }));

            expectTargetOnly(0x02, "put.headers.target");
            TestWire.writeResponse(output, 0x90);
            expectPlainWithId(0x02, "put.headers.rest");
            TestWire.writeResponse(output, 0x90);

            expectTargetOnly(0x02, "put.sendheaders.target");
            TestWire.writeResponse(output, 0x90);
            expectPlainWithId(0x02, "put.sendheaders.repeat");
            TestWire.writeResponse(output, 0x90);

            while (true) {
                TestWire.Packet packet = TestWire.readRequest(input);
                if (packet == null) {
                    check("put.body.eof", false, "peer closed");
                    return;
                }
                boolean finalPacket = packet.code == 0x82;
                check("put.body.opcode", packet.code == 0x02 || finalPacket,
                        "code=0x" + Integer.toHexString(packet.code));
                check("put.body.connection-id",
                        packet.has(TestWire.CONNECTION_ID),
                        "connection id missing");
                check("put.body.no-target", !packet.has(TestWire.TARGET),
                        "target present in body packet");
                if (finalPacket) {
                    TestWire.writeResponse(output,
                            ResponseCodes.OBEX_HTTP_OK);
                    return;
                }
                TestWire.writeResponse(output, 0x90);
            }
        }

        private TestWire.Packet expect(int code, String label)
                throws IOException {
            TestWire.Packet packet = TestWire.readRequest(input);
            if (packet == null) {
                throw new IOException(label + ": peer closed");
            }
            check(label + ".opcode", packet.code == code,
                    "expected 0x" + Integer.toHexString(code) + " got 0x"
                    + Integer.toHexString(packet.code));
            return packet;
        }

        private void expectTargetOnly(int code, String label)
                throws IOException {
            TestWire.Packet packet = expect(code, label);
            check(label + ".target", packet.has(TestWire.TARGET),
                    "target missing");
            check(label + ".connection-id",
                    !packet.has(TestWire.CONNECTION_ID),
                    "connection id must be omitted with target");
            check(label + ".first", packet.firstHeaderId() == TestWire.TARGET,
                    "first header is 0x"
                    + Integer.toHexString(packet.firstHeaderId()));
        }

        private void expectPlainWithId(int code, String label)
                throws IOException {
            TestWire.Packet packet = expect(code, label);
            check(label + ".target", !packet.has(TestWire.TARGET),
                    "target must not repeat");
            check(label + ".connection-id",
                    packet.has(TestWire.CONNECTION_ID),
                    "connection id missing");
        }

        private void check(String name, boolean ok, String detail) {
            checks++;
            if (!ok) {
                failures++;
                System.out.println("FAIL " + name + " " + detail);
            }
        }
    }

    private static final class BoundaryPeer implements Runnable {
        private final InputStream input;
        private final OutputStream output;
        volatile Throwable failure;
        int checks;
        int failures;

        BoundaryPeer(InputStream input, OutputStream output) {
            this.input = input;
            this.output = output;
        }

        public void run() {
            try {
                script();
            } catch (Throwable thrown) {
                failure = thrown;
            }
        }

        private void script() throws IOException {
            expect(0x80, "boundary.connect");
            TestWire.writeConnectResponse(output,
                    ResponseCodes.OBEX_HTTP_OK, MAX, ID);

            TestWire.Packet target = expect(0x03, "boundary.target");
            check("boundary.target.length",
                    target.declaredLength == MAX,
                    "length=" + target.declaredLength);
            check("boundary.target.only", target.headers.size() == 1,
                    "headers=" + target.headers.size());
            check("boundary.target.header", target.has(TestWire.TARGET),
                    "target missing");
            check("boundary.target.connection-id",
                    !target.has(TestWire.CONNECTION_ID),
                    "connection id must be omitted with target");
            TestWire.writeResponse(output, 0x90);

            TestWire.Packet rest = expect(0x03, "boundary.rest");
            check("boundary.rest.target", !rest.has(TestWire.TARGET),
                    "target must not repeat");
            check("boundary.rest.connection-id",
                    rest.has(TestWire.CONNECTION_ID),
                    "connection id missing after target");
            check("boundary.rest.name", rest.has(HeaderSet.NAME),
                    "name header missing");
            check("boundary.rest.length", rest.declaredLength <= MAX,
                    "length=" + rest.declaredLength);
            TestWire.writeResponse(output, 0x90);

            TestWire.Packet last = expect(0x83, "boundary.final");
            check("boundary.final.connection-id",
                    last.has(TestWire.CONNECTION_ID),
                    "connection id missing on final GET");
            TestWire.writeResponse(output, ResponseCodes.OBEX_HTTP_OK,
                    TestWire.headerObject(TestWire.END_OF_BODY,
                            new byte[] { (byte) 'y' }));
        }

        private TestWire.Packet expect(int code, String label)
                throws IOException {
            TestWire.Packet packet = TestWire.readRequest(input);
            if (packet == null) {
                throw new IOException(label + ": peer closed");
            }
            check(label + ".opcode", packet.code == code,
                    "expected 0x" + Integer.toHexString(code) + " got 0x"
                    + Integer.toHexString(packet.code));
            return packet;
        }

        private void check(String name, boolean ok, String detail) {
            checks++;
            if (!ok) {
                failures++;
                System.out.println("FAIL " + name + " " + detail);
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
