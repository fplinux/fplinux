// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InterruptedIOException;
import java.io.OutputStream;
import javax.microedition.io.StreamConnection;
import javax.microedition.io.StreamConnectionNotifier;

/**
 * Host/ARM test-only in-memory transport. Two connections share a pair of
 * byte queues; no Bluetooth, socket or native code is involved.
 */
final class Loopback {
    private Loopback() {
    }

    static StreamConnection[] pair() {
        Queue clientToServer = new Queue();
        Queue serverToClient = new Queue();
        return new StreamConnection[] {
            new Connection(serverToClient, clientToServer),
            new Connection(clientToServer, serverToClient)
        };
    }

    static final class Notifier implements StreamConnectionNotifier {
        private StreamConnection pending;
        private boolean closed;

        synchronized void deliver(StreamConnection connection) {
            pending = connection;
            notifyAll();
        }

        public synchronized StreamConnection acceptAndOpen()
                throws IOException {
            while (pending == null && !closed) {
                try {
                    wait();
                } catch (InterruptedException e) {
                    throw new InterruptedIOException("accept interrupted");
                }
            }
            if (closed) {
                throw new InterruptedIOException("notifier closed");
            }
            StreamConnection connection = pending;
            pending = null;
            return connection;
        }

        public synchronized void close() {
            closed = true;
            notifyAll();
        }
    }

    private static final class Connection implements StreamConnection {
        private final Queue input;
        private final Queue output;

        Connection(Queue input, Queue output) {
            this.input = input;
            this.output = output;
        }

        public InputStream openInputStream() {
            return new In(input);
        }

        public OutputStream openOutputStream() {
            return new Out(output);
        }

        public DataInputStream openDataInputStream() {
            return new DataInputStream(openInputStream());
        }

        public DataOutputStream openDataOutputStream() {
            return new DataOutputStream(openOutputStream());
        }

        public void close() {
            input.close();
            output.close();
        }
    }

    private static final class In extends InputStream {
        private final Queue queue;

        In(Queue queue) {
            this.queue = queue;
        }

        public int read() throws IOException {
            return queue.read();
        }

        public int read(byte[] data, int offset, int length)
                throws IOException {
            return queue.read(data, offset, length);
        }

        public int available() {
            return queue.available();
        }

        public void close() {
            queue.close();
        }
    }

    private static final class Out extends OutputStream {
        private final Queue queue;

        Out(Queue queue) {
            this.queue = queue;
        }

        public void write(int value) throws IOException {
            queue.write(new byte[] { (byte) value }, 0, 1);
        }

        public void write(byte[] data, int offset, int length)
                throws IOException {
            queue.write(data, offset, length);
        }

        public void flush() {
        }

        public void close() {
            queue.close();
        }
    }

    private static final class Queue {
        private byte[] data = new byte[512];
        private int read;
        private int write;
        private boolean closed;

        synchronized int available() {
            return write - read;
        }

        synchronized int read() throws IOException {
            while (read == write && !closed) {
                waitForData();
            }
            if (read == write) {
                return -1;
            }
            return data[read++] & 0xFF;
        }

        synchronized int read(byte[] target, int offset, int length)
                throws IOException {
            if (length == 0) {
                return 0;
            }
            while (read == write && !closed) {
                waitForData();
            }
            if (read == write) {
                return -1;
            }
            int count = length;
            if (count > write - read) {
                count = write - read;
            }
            System.arraycopy(data, read, target, offset, count);
            read += count;
            return count;
        }

        synchronized void write(byte[] source, int offset, int length)
                throws IOException {
            if (closed) {
                throw new IOException("queue closed");
            }
            ensure(length);
            System.arraycopy(source, offset, data, write, length);
            write += length;
            notifyAll();
        }

        synchronized void close() {
            closed = true;
            notifyAll();
        }

        private void waitForData() throws IOException {
            try {
                wait();
            } catch (InterruptedException e) {
                throw new InterruptedIOException("read interrupted");
            }
        }

        private void ensure(int extra) {
            if (write + extra <= data.length) {
                return;
            }
            int used = write - read;
            if (used + extra <= data.length) {
                System.arraycopy(data, read, data, 0, used);
                read = 0;
                write = used;
                return;
            }
            int capacity = data.length;
            while (capacity < used + extra) {
                capacity *= 2;
            }
            byte[] grown = new byte[capacity];
            System.arraycopy(data, read, grown, 0, used);
            data = grown;
            read = 0;
            write = used;
        }
    }
}
