// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import java.io.DataOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.Vector;
import javax.microedition.io.StreamConnection;
import javax.obex.HeaderSet;
import javax.obex.Operation;
import javax.obex.ResponseCodes;
import javax.obex.ServerRequestHandler;

/**
 * Server GET flush delivers a short buffered body before onGet returns.
 *
 * <p>The peer speaks the wire format directly. It receives the flushed byte in
 * a CONTINUE response, answers with a GET continuation, and then receives the
 * remaining bytes in the final End-Of-Body response. A repeated flush sends no
 * empty packet. An onGet without flush keeps the single final response, and an
 * ABORT during flush still confirms and ends the operation.</p>
 */
public final class ServerGetFlushTest {

    private static final byte FIRST = 0x41;
    private static final byte[] REST = { 0x42, 0x43 };
    private static final byte[] ALL = { FIRST, REST[0], REST[1] };

    private static int checks;
    private static int failures;

    private ServerGetFlushTest() {
    }

    public static int runAll() {
        checks = 0;
        failures = 0;
        try {
            flushScenario();
        } catch (Throwable failure) {
            failures++;
            System.out.println("FAIL flush uncaught " + failure);
            failure.printStackTrace();
        }
        try {
            noFlushScenario();
        } catch (Throwable failure) {
            failures++;
            System.out.println("FAIL no-flush uncaught " + failure);
            failure.printStackTrace();
        }
        try {
            abortScenario();
        } catch (Throwable failure) {
            failures++;
            System.out.println("FAIL abort uncaught " + failure);
            failure.printStackTrace();
        }
        try {
            dataCloseErrorScenario();
        } catch (Throwable failure) {
            failures++;
            System.out.println("FAIL data-close-error uncaught " + failure);
            failure.printStackTrace();
        }
        System.out.println("OBEX-GET-FLUSH pass=" + (checks - failures)
                + " fail=" + failures);
        return failures;
    }

    public static void main(String[] args) {
        if (runAll() != 0) {
            System.exit(1);
        }
    }

    private static void flushScenario() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        Handler handler = new Handler(Handler.FLUSH);
        ServerSessionImpl server = new ServerSessionImpl(pair[1], 255,
                handler, null, 7L, new ObexAuthTestPrimitive());
        Peer peer = new Peer(pair[0], Peer.FLUSH);
        server.start();
        Thread thread = new Thread(peer, "get-flush-peer");
        thread.start();
        try {
            check("flush.peer.finished", await(thread),
                    "peer thread still alive");
            addPeer(peer);
            check("flush.returned", handler.flushReturned,
                    "flush did not return after the continuation");
            check("flush.failure", handler.failure == null,
                    "handler failure=" + handler.failure);
        } finally {
            try {
                pair[0].close();
            } catch (IOException ignored) {
            }
            server.close();
            server.awaitFinished(3000);
        }
    }

    private static void noFlushScenario() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        Handler handler = new Handler(Handler.NO_FLUSH);
        ServerSessionImpl server = new ServerSessionImpl(pair[1], 255,
                handler, null, 7L, new ObexAuthTestPrimitive());
        Peer peer = new Peer(pair[0], Peer.NO_FLUSH);
        server.start();
        Thread thread = new Thread(peer, "get-no-flush-peer");
        thread.start();
        try {
            check("no-flush.peer.finished", await(thread),
                    "peer thread still alive");
            addPeer(peer);
            check("no-flush.not-flushed", !handler.flushReturned,
                    "onGet without flush reported a flush");
            check("no-flush.failure", handler.failure == null,
                    "handler failure=" + handler.failure);
        } finally {
            try {
                pair[0].close();
            } catch (IOException ignored) {
            }
            server.close();
            server.awaitFinished(3000);
        }
    }

    private static void abortScenario() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        Handler handler = new Handler(Handler.ABORT);
        ServerSessionImpl server = new ServerSessionImpl(pair[1], 255,
                handler, null, 7L, new ObexAuthTestPrimitive());
        Peer peer = new Peer(pair[0], Peer.ABORT);
        server.start();
        Thread thread = new Thread(peer, "get-flush-abort-peer");
        thread.start();
        try {
            check("abort.peer.finished", await(thread),
                    "peer thread still alive");
            addPeer(peer);
            check("abort.failed", handler.flushFailed,
                    "flush survived the ABORT");
            check("abort.ioexception", handler.flushIOException,
                    "flush did not report an IOException");
            check("abort.not-returned", !handler.flushReturned,
                    "flush returned after ABORT");
        } finally {
            try {
                pair[0].close();
            } catch (IOException ignored) {
            }
            server.close();
            server.awaitFinished(3000);
        }
    }

    private static void dataCloseErrorScenario() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        Handler handler = new Handler(Handler.DATA_CLOSE_ERROR);
        ServerSessionImpl server = new ServerSessionImpl(pair[1], 255,
                handler, null, 7L, new ObexAuthTestPrimitive());
        Peer peer = new Peer(pair[0], Peer.DATA_CLOSE_ERROR);
        server.start();
        Thread thread = new Thread(peer, "get-data-close-error-peer");
        thread.start();
        try {
            check("data-close-error.peer.finished", await(thread),
                    "peer thread still alive");
            addPeer(peer);
            check("data-close-error.failure", handler.failure == null,
                    "handler failure=" + handler.failure);
        } finally {
            try {
                pair[0].close();
            } catch (IOException ignored) {
            }
            server.close();
            server.awaitFinished(3000);
        }
    }

    private static void addPeer(Peer peer) {
        checks += peer.checks;
        failures += peer.failures;
        if (peer.failure != null) {
            failures++;
            System.out.println("FAIL peer uncaught " + peer.failure);
            peer.failure.printStackTrace();
        }
    }

    private static void readConnectResponse(InputStream input)
            throws IOException {
        int code = input.read();
        int high = input.read();
        int low = input.read();
        if (code < 0 || high < 0 || low < 0) {
            throw new IOException("truncated CONNECT response");
        }
        int declared = (high << 8) | low;
        if (declared < 3) {
            throw new IOException("bad CONNECT response length");
        }
        byte[] rest = new byte[declared - 3];
        int total = 0;
        while (total < rest.length) {
            int count = input.read(rest, total, rest.length - total);
            if (count < 0) {
                throw new IOException("truncated CONNECT response");
            }
            total += count;
        }
        if (code != ResponseCodes.OBEX_HTTP_OK) {
            throw new IOException("CONNECT response code " + code);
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
        static final int FLUSH = 0;
        static final int NO_FLUSH = 1;
        static final int ABORT = 2;
        static final int DATA_CLOSE_ERROR = 3;

        private final int mode;
        volatile boolean flushReturned;
        volatile boolean flushFailed;
        volatile boolean flushIOException;
        volatile String failure;

        Handler(int mode) {
            this.mode = mode;
        }

        public int onGet(Operation operation) {
            try {
                if (mode == DATA_CLOSE_ERROR) {
                    DataOutputStream data =
                            operation.openDataOutputStream();
                    data.write(ALL);
                    data.close();
                    return ResponseCodes.OBEX_HTTP_NOT_FOUND;
                }
                OutputStream output = operation.openOutputStream();
                if (mode == NO_FLUSH) {
                    output.write(ALL);
                    output.close();
                    return ResponseCodes.OBEX_HTTP_OK;
                }
                output.write(FIRST);
                output.flush();
                flushReturned = true;
                output.flush();
                output.write(REST);
                output.close();
                return ResponseCodes.OBEX_HTTP_OK;
            } catch (IOException failure) {
                flushFailed = true;
                flushIOException = true;
                this.failure = failure.toString();
                return ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
            } catch (RuntimeException failure) {
                flushFailed = true;
                this.failure = failure.toString();
                return ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
            }
        }

        public int onDelete(HeaderSet request, HeaderSet reply) {
            /*
             * A distinguishable reply catches a stale ABORT confirmation
             * being consumed as the next operation's response.
             */
            reply.setHeader(HeaderSet.NAME, "after-abort");
            return ResponseCodes.OBEX_HTTP_OK;
        }
    }

    private static final class Peer implements Runnable {
        static final int FLUSH = 0;
        static final int NO_FLUSH = 1;
        static final int ABORT = 2;
        static final int DATA_CLOSE_ERROR = 3;

        private final StreamConnection connection;
        private final int mode;
        volatile Throwable failure;
        int checks;
        int failures;

        Peer(StreamConnection connection, int mode) {
            this.connection = connection;
            this.mode = mode;
        }

        public void run() {
            try {
                script();
            } catch (Throwable failure) {
                this.failure = failure;
                try {
                    connection.close();
                } catch (IOException ignored) {
                }
            }
        }

        private void script() throws IOException {
            InputStream input = connection.openInputStream();
            OutputStream output = connection.openOutputStream();
            TestWire.writePacket(output, 0x80, new byte[] {
                0x10, 0, 0, (byte) 255
            }, new Vector());
            readConnectResponse(input);

            TestWire.writeResponse(output, 0x03);
            TestWire.Packet opening = TestWire.readRequest(input);
            require(opening != null && opening.code == 0x90,
                    "opening CONTINUE");
            require(!TestWire.hasBody(opening), "opening CONTINUE carried a body");

            TestWire.writeResponse(output, 0x83);
            TestWire.Packet flushed = TestWire.readRequest(input);
            if (mode == DATA_CLOSE_ERROR) {
                require(flushed != null
                        && flushed.code == ResponseCodes.OBEX_HTTP_NOT_FOUND,
                        "data-close error code");
                require(!TestWire.hasBody(flushed),
                        "DataOutputStream close sent a short body");
                return;
            }
            if (mode == NO_FLUSH) {
                require(flushed != null
                        && flushed.code == ResponseCodes.OBEX_HTTP_OK,
                        "no-flush final code");
                requireBody(flushed, TestWire.END_OF_BODY, ALL,
                        "no-flush End-Of-Body");
                return;
            }
            require(flushed != null && flushed.code == 0x90,
                    "flushed CONTINUE code");
            requireBody(flushed, TestWire.BODY, new byte[] { FIRST },
                    "flushed body");
            require(!TestWire.hasEndOfBody(flushed),
                    "flushed CONTINUE carried End-Of-Body");

            if (mode == ABORT) {
                TestWire.writeResponse(output, 0xFF);
                TestWire.Packet abort = TestWire.readRequest(input);
                require(abort != null
                        && abort.code == ResponseCodes.OBEX_HTTP_OK,
                        "ABORT confirmation");
                require(!TestWire.hasBody(abort), "ABORT confirmation carried a body");
                TestWire.writeResponse(output, 0x82);
                TestWire.Packet next = TestWire.readRequest(input);
                require(next != null
                        && next.code == ResponseCodes.OBEX_HTTP_OK,
                        "operation after flush ABORT");
                require("after-abort".equals(TestWire.textHeader(next,
                        HeaderSet.NAME)),
                        "operation after ABORT used a stale OK");
                require(!TestWire.hasBody(next),
                        "operation after ABORT carried a body");
                return;
            }

            TestWire.writeResponse(output, 0x83);
            TestWire.Packet last = TestWire.readRequest(input);
            require(last != null
                    && last.code == ResponseCodes.OBEX_HTTP_OK,
                    "final response code");
            requireBody(last, TestWire.END_OF_BODY, REST,
                    "final End-Of-Body");
            require(!last.has(TestWire.BODY),
                    "final response carried a Body header");
        }

        private void requireBody(TestWire.Packet packet, int id, byte[] wanted,
                String name) throws IOException {
            TestWire.Header header = packet.header(id);
            require(header != null
                    && TestWire.same(header.value, wanted), name);
            require(TestWire.bodyHeaderCount(packet) == 1,
                    name + " packet count");
        }


        private void require(boolean condition, String name)
                throws IOException {
            checks++;
            if (condition) {
                System.out.println("ok peer." + name);
            } else {
                failures++;
                System.out.println("FAIL peer." + name);
                throw new IOException(name);
            }
        }
    }
}
