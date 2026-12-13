// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InterruptedIOException;
import java.io.OutputStream;
import javax.microedition.io.StreamConnection;
import javax.obex.HeaderSet;
import javax.obex.Operation;
import javax.obex.ResponseCodes;

/**
 * Closing a GET input or Operation with an outstanding response.
 *
 * <p>An active read is interrupted and reports the bytes already copied. A
 * close after the GET packet was sent but before a read started consumes the
 * pending GET response and never accepts it as the ABORT confirmation. The
 * same session accepts the next operation, whose distinguishable reply must
 * not be a stale OK.</p>
 */
public final class OperationStreamCloseInterruptTest {

    private static int checks;
    private static int failures;

    private OperationStreamCloseInterruptTest() {
    }

    public static int runAll() {
        checks = 0;
        failures = 0;
        try {
            activeReadScenario();
        } catch (Throwable failure) {
            fail("active-read", failure);
        }
        try {
            partialReadScenario();
        } catch (Throwable failure) {
            fail("partial-read", failure);
        }
        try {
            owedCloseScenario();
        } catch (Throwable failure) {
            fail("owed-close", failure);
        }
        System.out.println("OBEX-GET-CLOSE-INTERRUPT pass="
                + (checks - failures) + " fail=" + failures);
        return failures;
    }

    public static void main(String[] args) {
        if (runAll() != 0) {
            System.exit(1);
        }
    }

    private static void fail(String name, Throwable failure) {
        failures++;
        System.out.println("FAIL " + name + " uncaught " + failure);
        failure.printStackTrace();
    }

    private static void activeReadScenario() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        ObservedConnection observed = new ObservedConnection(pair[0],
                "close-interrupt-reader");
        Peer peer = new Peer(pair[1], Peer.ACTIVE_READ);
        Thread thread = new Thread(peer, "close-interrupt-peer");
        thread.start();
        ClientSessionImpl client = new ClientSessionImpl(observed, 255,
                new ObexAuthTestPrimitive());
        InputStream input = null;
        try {
            check("active.connect", client.connect(null).getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "connect failed");
            Operation operation = client.get(null);
            input = operation.openInputStream();

            final InputStream readerInput = input;
            final Throwable[] readerResult = new Throwable[1];
            Thread reader = new Thread(new Runnable() {
                public void run() {
                    try {
                        readerInput.read();
                    } catch (Throwable failure) {
                        readerResult[0] = failure;
                    }
                }
            }, "close-interrupt-reader");
            reader.start();

            check("active.reader.pending", observed.awaitReader(),
                    "reader did not enter the transport read");
            input.close();
            check("active.reader.finished", await(reader),
                    "reader thread still alive");
            check("active.reader.interrupted",
                    readerResult[0] instanceof InterruptedIOException,
                    "reader result=" + readerResult[0]);

            int delete = client.delete(null).getResponseCode();
            check("active.next-operation",
                    delete == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(delete));
            check("active.peer.finished", await(thread),
                    "peer thread still alive");
            check("active.next-operation.header",
                    "after-interrupt".equals(peer.deleteName),
                    "stale ABORT confirmation");
        } finally {
            if (input != null) {
                try {
                    input.close();
                } catch (IOException ignored) {
                }
            }
            client.close();
            if (!await(thread)) {
                check("active.peer.finished", false, "peer thread still alive");
            }
            if (peer.failure != null) {
                check("active.peer.failure", false, peer.failure.toString());
            }
        }
    }

    private static void partialReadScenario() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        ObservedConnection observed = new ObservedConnection(pair[0],
                "partial-reader");
        Peer peer = new Peer(pair[1], Peer.PARTIAL_READ);
        Thread thread = new Thread(peer, "partial-read-peer");
        thread.start();
        ClientSessionImpl client = new ClientSessionImpl(observed, 255,
                new ObexAuthTestPrimitive());
        InputStream input = null;
        try {
            check("partial.connect", client.connect(null).getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "connect failed");
            Operation operation = client.get(null);
            input = operation.openInputStream();

            final InputStream readerInput = input;
            final Throwable[] readerResult = new Throwable[1];
            Thread reader = new Thread(new Runnable() {
                public void run() {
                    try {
                        readerInput.read(new byte[10], 0, 10);
                    } catch (Throwable failure) {
                        readerResult[0] = failure;
                    }
                }
            }, "partial-reader");
            reader.start();

            check("partial.pending", peer.awaitContinuationPending()
                    && observed.awaitReader(),
                    "reader did not enter the next transport read");
            input.close();
            check("partial.reader.finished", await(reader),
                    "reader thread still alive");
            Throwable failure = readerResult[0];
            check("partial.reader.interrupted",
                    failure instanceof InterruptedIOException,
                    "reader result=" + failure);
            check("partial.bytes-transferred",
                    failure instanceof InterruptedIOException
                    && ((InterruptedIOException) failure).bytesTransferred == 2,
                    "bytesTransferred="
                    + (failure instanceof InterruptedIOException
                    ? String.valueOf(((InterruptedIOException) failure)
                            .bytesTransferred) : "?"));

            int delete = client.delete(null).getResponseCode();
            check("partial.next-operation",
                    delete == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(delete));
            check("partial.peer.finished", await(thread),
                    "peer thread still alive");
            check("partial.next-operation.header",
                    "after-partial".equals(peer.deleteName),
                    "stale ABORT confirmation");
        } finally {
            if (input != null) {
                try {
                    input.close();
                } catch (IOException ignored) {
                }
            }
            client.close();
            if (!await(thread)) {
                check("partial.peer.finished", false, "peer thread still alive");
            }
            if (peer.failure != null) {
                check("partial.peer.failure", false, peer.failure.toString());
            }
        }
    }

    private static void owedCloseScenario() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        final GatedConnection gated = new GatedConnection(pair[0]);
        final Signal openerDone = new Signal();
        final Signal closeDone = new Signal();
        final Peer peer = new Peer(pair[1], Peer.OWED_CLOSE, openerDone);
        Thread peerThread = new Thread(peer, "owed-close-peer");
        peerThread.start();
        ClientSessionImpl client = new ClientSessionImpl(gated, 255,
                new ObexAuthTestPrimitive());
        try {
            check("owed.connect", client.connect(null).getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "connect failed");
            final Operation operation = client.get(null);
            final Throwable[] openerResult = new Throwable[1];
            Thread opener = new Thread(new Runnable() {
                public void run() {
                    try {
                        operation.openInputStream();
                    } catch (Throwable failure) {
                        openerResult[0] = failure;
                    } finally {
                        openerDone.set();
                    }
                }
            }, "owed-close-opener");
            opener.start();

            check("owed.packet-sent", gated.awaitFinalWritten(),
                    "GET_FINAL was not sent");
            Thread releaser = new Thread(new Runnable() {
                public void run() {
                    try {
                        peerAwaitAbort(peer);
                        gated.release();
                    } catch (InterruptedException ignored) {
                    }
                }
            }, "owed-close-releaser");
            releaser.start();

            /*
             * The peer does not answer the GET until it receives ABORT. The
             * releaser opens the gate as soon as ABORT is seen, and the peer
             * delays its ACK until the opener has finished. close() therefore
             * cannot return before the sending thread is interrupted.
             */
            final Throwable[] closeResult = new Throwable[1];
            Thread closer = new Thread(new Runnable() {
                public void run() {
                    try {
                        operation.close();
                    } catch (Throwable failure) {
                        closeResult[0] = failure;
                    } finally {
                        closeDone.set();
                    }
                }
            }, "owed-close-closer");
            closer.start();

            boolean closed = closeDone.await(5000L);
            check("owed.close-returned", closed,
                    "close blocked before sending ABORT");
            if (!closed) {
                pair[0].close();
                pair[1].close();
            }
            check("owed.opener-before-close", openerDone.isSet(),
                    "close returned before the reader was released");
            gated.release();
            check("owed.close.failure", closeResult[0] == null,
                    "close failure=" + closeResult[0]);
            check("owed.opener.finished", await(opener),
                    "openInputStream thread still alive");
            check("owed.opener.interrupted",
                    openerResult[0] instanceof InterruptedIOException,
                    "opener result=" + openerResult[0]);
            check("owed.abort-sent", peer.abortSeen,
                    "the peer waiting for ABORT did not receive it");
            if (closed) {
                int delete = client.delete(null).getResponseCode();
                check("owed.next-operation",
                        delete == ResponseCodes.OBEX_HTTP_OK,
                        "code=0x" + Integer.toHexString(delete));
                check("owed.next-operation.header",
                        "after-owed".equals(peer.deleteName),
                        "stale response after owed close");
            }
            check("owed.peer.finished", await(peerThread),
                    "peer thread still alive");
        } finally {
            gated.release();
            openerDone.set();
            try {
                client.close();
            } catch (IOException ignored) {
            }
            if (!await(peerThread)) {
                check("owed.peer.finished", false, "peer thread still alive");
            }
            if (peer.failure != null) {
                check("owed.peer.failure", false, peer.failure.toString());
            }
        }
    }

    private static void peerAwaitAbort(Peer peer) throws InterruptedException {
        peer.awaitAbortSeen();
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

    private static final class Signal {
        private boolean set;

        synchronized void set() {
            set = true;
            notifyAll();
        }

        synchronized boolean isSet() {
            return set;
        }

        synchronized boolean await(long timeout) {
            long deadline = System.currentTimeMillis() + timeout;
            while (!set) {
                long remaining = deadline - System.currentTimeMillis();
                if (remaining <= 0L) {
                    return false;
                }
                try {
                    wait(remaining);
                } catch (InterruptedException e) {
                    return false;
                }
            }
            return true;
        }
    }

    private static final class ObservedConnection implements StreamConnection {
        private final StreamConnection delegate;
        private final String readerName;
        private boolean readerEntered;

        ObservedConnection(StreamConnection delegate, String readerName) {
            this.delegate = delegate;
            this.readerName = readerName;
        }

        synchronized boolean awaitReader() throws InterruptedException {
            long deadline = System.currentTimeMillis() + 5000L;
            while (!readerEntered) {
                long remaining = deadline - System.currentTimeMillis();
                if (remaining <= 0L) {
                    return false;
                }
                wait(remaining);
            }
            return true;
        }

        private synchronized void readerEntered() {
            readerEntered = true;
            notifyAll();
        }

        public InputStream openInputStream() throws IOException {
            final InputStream input = delegate.openInputStream();
            return new InputStream() {
                public int read() throws IOException {
                    mark();
                    return input.read();
                }

                public int read(byte[] buffer, int offset, int length)
                        throws IOException {
                    mark();
                    return input.read(buffer, offset, length);
                }

                private void mark() {
                    if (readerName.equals(Thread.currentThread().getName())) {
                        readerEntered();
                    }
                }

                public void close() throws IOException {
                    input.close();
                }
            };
        }

        public DataInputStream openDataInputStream() throws IOException {
            return new DataInputStream(openInputStream());
        }

        public OutputStream openOutputStream() throws IOException {
            return delegate.openOutputStream();
        }

        public DataOutputStream openDataOutputStream() throws IOException {
            return new DataOutputStream(openOutputStream());
        }

        public void close() throws IOException {
            delegate.close();
        }
    }

    private static final class GatedConnection implements StreamConnection {
        private final StreamConnection delegate;
        private boolean gateTaken;
        private boolean finalWritten;
        private boolean released;

        GatedConnection(StreamConnection delegate) {
            this.delegate = delegate;
        }

        synchronized boolean awaitFinalWritten() throws InterruptedException {
            long deadline = System.currentTimeMillis() + 5000L;
            while (!finalWritten) {
                long remaining = deadline - System.currentTimeMillis();
                if (remaining <= 0L) {
                    return false;
                }
                wait(remaining);
            }
            return true;
        }

        synchronized void release() {
            released = true;
            notifyAll();
        }

        private synchronized boolean takeGate() {
            if (gateTaken) {
                return false;
            }
            gateTaken = true;
            return true;
        }

        private void blockGate() throws IOException {
            synchronized (this) {
                finalWritten = true;
                notifyAll();
                long deadline = System.currentTimeMillis() + 5000L;
                while (!released) {
                    long remaining = deadline - System.currentTimeMillis();
                    if (remaining <= 0L) {
                        throw new IOException("GET_FINAL gate timed out");
                    }
                    try {
                        wait(remaining);
                    } catch (InterruptedException e) {
                        throw new IOException("GET_FINAL gate interrupted");
                    }
                }
            }
        }

        public InputStream openInputStream() throws IOException {
            final InputStream input = delegate.openInputStream();
            return new InputStream() {
                public int read() throws IOException {
                    return input.read();
                }

                public int read(byte[] buffer, int offset, int length)
                        throws IOException {
                    return input.read(buffer, offset, length);
                }

                public void close() throws IOException {
                    input.close();
                }
            };
        }

        public DataInputStream openDataInputStream() throws IOException {
            return new DataInputStream(openInputStream());
        }

        public OutputStream openOutputStream() throws IOException {
            final OutputStream output = delegate.openOutputStream();
            return new OutputStream() {
                public void write(int value) throws IOException {
                    output.write(value);
                }

                public void write(byte[] buffer, int offset, int length)
                        throws IOException {
                    output.write(buffer, offset, length);
                    if (length > 0 && (buffer[offset] & 0xFF) == 0x83
                            && takeGate()) {
                        blockGate();
                    }
                }

                public void flush() throws IOException {
                    output.flush();
                }

                public void close() throws IOException {
                    output.close();
                }
            };
        }

        public DataOutputStream openDataOutputStream() throws IOException {
            return new DataOutputStream(openOutputStream());
        }

        public void close() throws IOException {
            delegate.close();
        }
    }

    private static final class Peer implements Runnable {
        static final int ACTIVE_READ = 0;
        static final int PARTIAL_READ = 1;
        static final int OWED_CLOSE = 2;

        private final StreamConnection connection;
        private final int mode;
        private final Signal openerDone;
        private boolean continuationPending;
        volatile boolean abortSeen;
        volatile String deleteName;
        volatile Throwable failure;

        Peer(StreamConnection connection, int mode) {
            this(connection, mode, null);
        }

        Peer(StreamConnection connection, int mode, Signal openerDone) {
            this.connection = connection;
            this.mode = mode;
            this.openerDone = openerDone;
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

        synchronized boolean awaitContinuationPending()
                throws InterruptedException {
            while (!continuationPending) {
                long deadline = System.currentTimeMillis() + 5000L;
                long remaining = deadline - System.currentTimeMillis();
                if (remaining <= 0L) {
                    return false;
                }
                wait(remaining);
            }
            return true;
        }

        synchronized boolean awaitAbortSeen() throws InterruptedException {
            long deadline = System.currentTimeMillis() + 5000L;
            while (!abortSeen) {
                long remaining = deadline - System.currentTimeMillis();
                if (remaining <= 0L) {
                    return false;
                }
                wait(remaining);
            }
            return true;
        }

        private void script() throws IOException {
            InputStream input = connection.openInputStream();
            OutputStream output = connection.openOutputStream();
            TestWire.Packet connect = TestWire.readRequest(input);
            if (connect == null || connect.code != 0x80) {
                throw new IOException("expected CONNECT");
            }
            TestWire.writeConnectResponse(output, ResponseCodes.OBEX_HTTP_OK,
                    255, 7L);
            expect(input, 0x03);
            TestWire.writeResponse(output, 0x90);
            if (mode == OWED_CLOSE) {
                expect(input, 0x83);
                /*
                 * Delay the response until ABORT arrives. This is the peer
                 * state where close must not block on the pending response
                 * before sending ABORT.
                 */
                expect(input, 0xFF);
                synchronized (this) {
                    abortSeen = true;
                    notifyAll();
                }
                TestWire.writeResponse(output, ResponseCodes.OBEX_HTTP_OK,
                        TestWire.headerObject(HeaderSet.NAME,
                                text("owed-get")));
                if (openerDone != null) {
                    openerDone.await(5000L);
                }
                TestWire.writeResponse(output, ResponseCodes.OBEX_HTTP_OK);
                TestWire.Packet delete = TestWire.readRequest(input);
                if (delete == null || delete.code != 0x82) {
                    throw new IOException("expected DELETE after owed close");
                }
                deleteName = "after-owed";
                TestWire.writeResponse(output, ResponseCodes.OBEX_HTTP_OK,
                        TestWire.headerObject(HeaderSet.NAME,
                                text("after-owed")));
                return;
            }
            if (mode == PARTIAL_READ) {
                expect(input, 0x83);
                TestWire.writeResponse(output, 0x90,
                        TestWire.headerObject(TestWire.BODY,
                                new byte[] { 0x41, 0x42 }));
                expect(input, 0x83);
                synchronized (this) {
                    continuationPending = true;
                    notifyAll();
                }
                expect(input, 0xFF);
                synchronized (this) {
                    abortSeen = true;
                    notifyAll();
                }
                TestWire.writeResponse(output, 0x90);
                TestWire.writeResponse(output, ResponseCodes.OBEX_HTTP_OK);
            } else {
                expect(input, 0x83);
                TestWire.writeResponse(output, 0x90);
                expect(input, 0x83);
                expect(input, 0xFF);
                synchronized (this) {
                    abortSeen = true;
                    notifyAll();
                }
                TestWire.writeResponse(output, 0x90,
                        TestWire.headerObject(TestWire.BODY,
                                new byte[] { 1 }));
                TestWire.writeResponse(output, ResponseCodes.OBEX_HTTP_OK);
            }
            TestWire.Packet delete = TestWire.readRequest(input);
            if (delete == null || delete.code != 0x82) {
                throw new IOException("expected DELETE");
            }
            deleteName = mode == PARTIAL_READ ? "after-partial"
                    : "after-interrupt";
            TestWire.writeResponse(output, ResponseCodes.OBEX_HTTP_OK,
                    TestWire.headerObject(HeaderSet.NAME,
                            text(deleteName)));
        }

        private void expect(InputStream input, int code) throws IOException {
            TestWire.Packet packet = TestWire.readRequest(input);
            if (packet == null || packet.code != code) {
                throw new IOException("expected opcode 0x"
                        + Integer.toHexString(code));
            }
        }

        private static byte[] text(String value) {
            byte[] bytes = new byte[value.length() * 2 + 2];
            for (int i = 0; i < value.length(); i++) {
                char c = value.charAt(i);
                bytes[i * 2] = (byte) (c >> 8);
                bytes[i * 2 + 1] = (byte) c;
            }
            return bytes;
        }
    }
}
