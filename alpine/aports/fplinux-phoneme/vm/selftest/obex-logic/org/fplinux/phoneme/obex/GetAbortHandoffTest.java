// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import javax.microedition.io.StreamConnection;
import javax.obex.Operation;

/** Concurrent GET reader hands the ABORT response to abort(), not to EOF handling. */
public final class GetAbortHandoffTest {
    private static int checks;
    private static int failures;

    public static void main(String[] args) throws Exception {
        StreamConnection[] pair = Loopback.pair();
        final ObservedConnection observed = new ObservedConnection(pair[0]);
        final ClientSessionImpl client = new ClientSessionImpl(observed, 255,
                new ObexAuthTestPrimitive());
        final Peer peer = new Peer(pair[1]);
        final Deadline deadline = new Deadline(pair);
        new Thread(deadline, "abort-deadline").start();
        Thread peerThread = new Thread(peer, "abort-peer");
        peerThread.start();
        try {
            check("connect", client.connect(null).getResponseCode() == 0xA0);
            final Operation op = client.get(null);
            final InputStream stream = op.openInputStream();
            final Throwable[] readerResult = new Throwable[1];
            Thread reader = new Thread(new Runnable() {
                public void run() {
                    try { stream.read(); }
                    catch (Throwable e) { readerResult[0] = e; }
                    finally { observed.readerFinished(); }
                }
            }, "abort-reader");
            reader.start();
            check("reader.blocked", observed.awaitReader());
            Throwable abortFailure = null;
            try { op.abort(); } catch (Throwable e) { abortFailure = e; }
            boolean readerDone = observed.awaitReaderDone();
            if (!readerDone) observed.close();
            check("abort.confirmed", abortFailure == null && peer.abortSeen);
            check("reader.ioexception", readerDone
                    && readerResult[0] instanceof IOException);
            check("fetch.continuation", peer.continuationSeen);
            check("barrier.no-timeout", !observed.barrierTimedOut);
            boolean reusable = false;
            try { reusable = client.delete(null).getResponseCode() == 0xA0; }
            catch (IOException expected) { }
            check("next.delete", reusable);
            client.close();
            boolean peerDone = peer.awaitFinished();
            if (!peerDone) observed.close();
            check("peer.finished", peerDone && peer.failure == null
                    && peer.deleteSeen);
        } finally {
            try {
                pair[0].close();
                pair[1].close();
                client.close();
            } finally {
                deadline.finish();
            }
        }
        check("deadline", !deadline.timedOut);
        System.out.println("OBEX-GET-ABORT-HANDOFF pass=" + (checks - failures)
                + " fail=" + failures);
        if (failures != 0) System.exit(1);
    }

    private static void check(String name, boolean ok) {
        checks++;
        if (!ok) { failures++; System.out.println("FAIL " + name); }
        else System.out.println("ok " + name);
    }

    private static final class Peer implements Runnable {
        private final StreamConnection connection;
        private boolean finished;
        volatile boolean abortSeen;
        volatile boolean continuationSeen;
        volatile boolean deleteSeen;
        volatile Throwable failure;
        Peer(StreamConnection connection) { this.connection = connection; }
        public void run() {
            try {
                InputStream in = connection.openInputStream();
                OutputStream out = connection.openOutputStream();
                expect(in, 0x80);
                TestWire.writeConnectResponse(out, 0xA0, 255, 7);
                expect(in, 0x03);
                TestWire.writeResponse(out, 0x90);
                expect(in, 0x83);
                TestWire.writeResponse(out, 0x90);
                expect(in, 0x83);
                continuationSeen = true;
                expect(in, 0xFF);
                abortSeen = true;
                TestWire.writeResponse(out, 0x90,
                        TestWire.headerObject(TestWire.BODY, new byte[] {1}));
                TestWire.writeResponse(out, 0xA0);
                expect(in, 0x82);
                deleteSeen = true;
                TestWire.writeResponse(out, 0xA0);
            } catch (Throwable e) {
                failure = e;
                try { connection.close(); } catch (IOException ignored) { }
            } finally {
                synchronized (this) {
                    finished = true;
                    notifyAll();
                }
            }
        }
        synchronized boolean awaitFinished() throws InterruptedException {
            long end = System.currentTimeMillis() + 3000;
            while (!finished) {
                long remaining = end - System.currentTimeMillis();
                if (remaining <= 0) return false;
                wait(remaining);
            }
            return true;
        }
        private void expect(InputStream input, int code) throws IOException {
            TestWire.Packet packet = TestWire.readRequest(input);
            if (packet == null || packet.code != code)
                throw new IOException("expected opcode " + code);
        }
    }

    private static final class ObservedConnection implements StreamConnection {
        private final StreamConnection delegate;
        private boolean readerEntered;
        private boolean readerDone;
        volatile boolean barrierTimedOut;
        ObservedConnection(StreamConnection delegate) { this.delegate = delegate; }
        synchronized void readerFinished() {
            readerDone = true;
            notifyAll();
        }
        synchronized boolean awaitReader() throws InterruptedException {
            long end = System.currentTimeMillis() + 3000;
            while (!readerEntered) {
                long remaining = end - System.currentTimeMillis();
                if (remaining <= 0) return false;
                wait(remaining);
            }
            return readerEntered;
        }
        synchronized boolean awaitReaderDone() throws InterruptedException {
            long end = System.currentTimeMillis() + 3000;
            while (!readerDone) {
                long remaining = end - System.currentTimeMillis();
                if (remaining <= 0) return false;
                wait(remaining);
            }
            return true;
        }
        public InputStream openInputStream() throws IOException {
            final InputStream input = delegate.openInputStream();
            return new InputStream() {
                public int read() throws IOException {
                    if ("abort-reader".equals(Thread.currentThread().getName())) {
                        synchronized (ObservedConnection.this) {
                            readerEntered = true;
                            ObservedConnection.this.notifyAll();
                        }
                    }
                    return input.read();
                }
                public void close() throws IOException { input.close(); }
            };
        }
        public OutputStream openOutputStream() throws IOException {
            final OutputStream output = delegate.openOutputStream();
            return new OutputStream() {
                private boolean abortPacket;

                public void write(int value) throws IOException {
                    output.write(value);
                }

                public void write(byte[] bytes, int offset, int length)
                        throws IOException {
                    abortPacket = length > 0 && (bytes[offset] & 0xFF) == 0xFF;
                    output.write(bytes, offset, length);
                }

                public void flush() throws IOException {
                    output.flush();
                    if (!abortPacket) {
                        return;
                    }
                    synchronized (ObservedConnection.this) {
                        long end = System.currentTimeMillis() + 3000;
                        while (!readerDone) {
                            long remaining = end - System.currentTimeMillis();
                            if (remaining <= 0) {
                                barrierTimedOut = true;
                                throw new IOException("ABORT reader barrier timed out");
                            }
                            try {
                                ObservedConnection.this.wait(remaining);
                            } catch (InterruptedException e) {
                                throw new IOException("ABORT reader barrier interrupted");
                            }
                        }
                    }
                }

                public void close() throws IOException { output.close(); }
            };
        }
        public DataInputStream openDataInputStream() throws IOException {
            return new DataInputStream(openInputStream());
        }
        public DataOutputStream openDataOutputStream() throws IOException {
            return new DataOutputStream(openOutputStream());
        }
        public void close() throws IOException { delegate.close(); }
    }

    private static final class Deadline implements Runnable {
        private final StreamConnection[] pair;
        private boolean finished;
        volatile boolean timedOut;

        Deadline(StreamConnection[] pair) { this.pair = pair; }
        synchronized void finish() {
            finished = true;
            notifyAll();
        }
        public void run() {
            synchronized (this) {
                long end = System.currentTimeMillis() + 15000;
                while (!finished) {
                    long remaining = end - System.currentTimeMillis();
                    if (remaining <= 0) break;
                    try { wait(remaining); }
                    catch (InterruptedException e) { break; }
                }
                if (finished) return;
                timedOut = true;
            }
            try { pair[0].close(); } catch (IOException ignored) { }
            try { pair[1].close(); } catch (IOException ignored) { }
        }
    }
}
