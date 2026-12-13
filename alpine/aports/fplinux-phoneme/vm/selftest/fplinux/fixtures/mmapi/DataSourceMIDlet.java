/* SPDX-License-Identifier: GPL-2.0-only */
package fplinux.fixtures.mmapi;

import java.io.IOException;
import javax.microedition.media.Control;
import javax.microedition.media.Manager;
import javax.microedition.media.MediaException;
import javax.microedition.media.Player;
import javax.microedition.media.protocol.ContentDescriptor;
import javax.microedition.media.protocol.DataSource;
import javax.microedition.media.protocol.SourceStream;
import javax.microedition.midlet.MIDlet;

/**
 * Checks the JSR-135 DataSource/SourceStream path used by games that play
 * resources through Manager.createPlayer(DataSource). No audio device is
 * needed: the headless runtime rejects audio preparation, which still
 * exercises source start, read and release.
 */
public final class DataSourceMIDlet extends MIDlet {
    protected void startApp() {
        try {
            constants();
            looseSource();
            strictClose();
            emptySource();
            nullSource();
            cancelSource();
            System.out.println("PM-MMAPI-DS done");
        } catch (Throwable failure) {
            System.out.println("PM-MMAPI-DS FAIL " + failure);
            failure.printStackTrace();
        } finally {
            notifyDestroyed();
        }
    }

    private static void constants() {
        require(SourceStream.NOT_SEEKABLE == 0, "NOT_SEEKABLE");
        require(SourceStream.SEEKABLE_TO_START == 1, "SEEKABLE_TO_START");
        require(SourceStream.RANDOM_ACCESSIBLE == 2, "RANDOM_ACCESSIBLE");
        ContentDescriptor descriptor = new ContentDescriptor("audio/x-wav");
        require("audio/x-wav".equals(descriptor.getContentType()),
                "ContentDescriptor type");
        System.out.println("PM-MMAPI-DS constants");
    }

    private static void looseSource() throws Exception {
        ByteSource source = new ByteSource(wave(), "audio/x-wav", "fixture:loose",
                                           false, false);
        Player player = Manager.createPlayer(source);
        require(source.starts == 0, "source started before read");
        require(source.reads == 0, "source read before realize");
        try {
            player.prefetch();
            throw new RuntimeException("headless audio was accepted");
        } catch (MediaException expected) {
            require(player.getState() == Player.UNREALIZED,
                    "failed preparation changed the state");
            require(source.starts == 1, "source did not start before read");
            require(source.stops == 1,
                    "source was not stopped after failed preparation");
            require(source.disconnects == 1,
                    "source was not disconnected after failed preparation");
        } finally {
            player.close();
        }
        require(source.connects == 0, "connected source reconnected");
        require(source.starts == 1, "start calls " + source.starts);
        require(source.stops == 1, "stop calls " + source.stops);
        require(source.disconnects == 1, "disconnect calls " + source.disconnects);
        require(source.bytesRead == source.data.length,
                "bytes read " + source.bytesRead + " of " + source.data.length);
        System.out.println("PM-MMAPI-DS loose connect=0 start=1 stop=1 "
                           + "disconnect=1 bytes=" + source.bytesRead);
    }

    private static void cancelSource() throws Exception {
        final CancelSource source = new CancelSource();
        final Player player = Manager.createPlayer(source);
        Thread reader = new Thread(new Runnable() {
            public void run() {
                try {
                    player.prefetch();
                } catch (MediaException expected) {
                }
            }
        });
        reader.start();
        source.awaitRead(3000);
        player.close();
        join(reader, 3000);
        require(!reader.isAlive(), "cancel reader stayed blocked");
        require(source.starts == 1, "cancel start calls " + source.starts);
        require(source.stops == 1, "cancel stop calls " + source.stops);
        require(source.disconnects == 1,
                "cancel disconnect calls " + source.disconnects);
        System.out.println("PM-MMAPI-DS cancel start=1 stop=1 disconnect=1");
    }

    private static void strictClose() throws Exception {
        ByteSource source = new ByteSource(wave(), "audio/x-wav", "fixture:strict",
                                           true, false);
        Player player = Manager.createPlayer(source);
        require(source.connects == 1, "Manager did not connect the source");
        require(source.starts == 0, "source started before read");
        player.close();
        require(source.starts == 0, "closed player started the source");
        require(source.stops == 0, "closed unstarted source was stopped");
        require(source.disconnects == 1, "close did not disconnect the source");
        System.out.println("PM-MMAPI-DS strict connect=1 start=0 stop=0 "
                           + "disconnect=1");
    }

    private static void emptySource() throws Exception {
        ByteSource source = new ByteSource(new byte[0], "audio/x-wav",
                                           "fixture:empty", false, true);
        try {
            Manager.createPlayer(source);
            throw new RuntimeException("empty DataSource was accepted");
        } catch (MediaException expected) {
        }
        require(source.connects == 0, "empty source was connected");
        require(source.disconnects == 0, "empty source was disconnected");
        System.out.println("PM-MMAPI-DS empty exception=MediaException");
    }

    private static void nullSource() throws Exception {
        try {
            Manager.createPlayer((DataSource)null);
            throw new RuntimeException("null DataSource was accepted");
        } catch (IllegalArgumentException expected) {
        }
        System.out.println("PM-MMAPI-DS null=IllegalArgumentException");
    }

    private static void join(Thread thread, long milliseconds)
            throws InterruptedException {
        long deadline = System.currentTimeMillis() + milliseconds;
        while (thread.isAlive() && System.currentTimeMillis() < deadline) {
            Thread.sleep(10L);
        }
    }

    static void require(boolean condition, String message) {
        if (!condition) {
            throw new RuntimeException(message);
        }
    }

    static byte[] wave() {
        byte[] bytes = new byte[1644];
        byte[] header = {
            82, 73, 70, 70, 100, 6, 0, 0, 87, 65, 86, 69,
            102, 109, 116, 32, 16, 0, 0, 0, 1, 0, 1, 0,
            64, 31, 0, 0, (byte)128, 62, 0, 0, 2, 0, 16, 0,
            100, 97, 116, 97, 64, 6, 0, 0
        };
        System.arraycopy(header, 0, bytes, 0, header.length);
        for (int i = 0; i < 800; i++) {
            short sample = (short)((i / 10 % 2 == 0) ? 6000 : -6000);
            bytes[44 + i * 2] = (byte)sample;
            bytes[45 + i * 2] = (byte)(sample >> 8);
        }
        return bytes;
    }

    private static final class ByteSource extends DataSource {
        private final byte[] data;
        private final String type;
        private final boolean requireConnect;
        private final boolean empty;
        private final ContentDescriptor descriptor;
        private final ByteStream stream;
        int connects;
        int starts;
        int stops;
        int disconnects;
        int reads;
        int bytesRead;

        ByteSource(byte[] data, String type, String locator,
                   boolean requireConnect, boolean empty) {
            super(locator);
            this.data = data;
            this.type = type;
            this.requireConnect = requireConnect;
            this.empty = empty;
            descriptor = new ContentDescriptor(type);
            stream = new ByteStream();
        }

        private void requireConnected() {
            if (requireConnect && connects == 0) {
                throw new IllegalStateException("not connected");
            }
        }

        public String getContentType() {
            requireConnected();
            return type;
        }

        public void connect() {
            connects++;
        }

        public void disconnect() {
            disconnects++;
        }

        public void start() {
            starts++;
        }

        public void stop() {
            stops++;
        }

        public SourceStream[] getStreams() {
            requireConnected();
            return empty ? new SourceStream[0] : new SourceStream[] { stream };
        }

        public Control[] getControls() {
            return new Control[0];
        }

        public Control getControl(String controlType) {
            return null;
        }

        private final class ByteStream implements SourceStream {
            private int position;

            public ContentDescriptor getContentDescriptor() {
                return descriptor;
            }

            public long getContentLength() {
                return data.length;
            }

            public int read(byte[] buffer, int offset, int length)
                    throws IOException {
                if (starts != 1) {
                    throw new RuntimeException("stream read before start");
                }
                reads++;
                if (position >= data.length) {
                    return -1;
                }
                int count = Math.min(length, data.length - position);
                System.arraycopy(data, position, buffer, offset, count);
                position += count;
                bytesRead += count;
                return count;
            }

            public int getTransferSize() {
                return -1;
            }

            public long seek(long where) {
                position = (int)Math.max(0, Math.min(where, data.length - 1));
                return position;
            }

            public long tell() {
                return position;
            }

            public int getSeekType() {
                return RANDOM_ACCESSIBLE;
            }

            public Control[] getControls() {
                return new Control[0];
            }

            public Control getControl(String controlType) {
                return null;
            }
        }
    }

    /** A source whose first read blocks until stop()/disconnect() cancels it. */
    private static final class CancelSource extends DataSource {
        private final ContentDescriptor descriptor =
                new ContentDescriptor("audio/x-wav");
        private final CancelStream stream = new CancelStream();
        int starts;
        int stops;
        int disconnects;

        CancelSource() {
            super("fixture:cancel");
        }

        public String getContentType() {
            return "audio/x-wav";
        }

        public void connect() {
        }

        public void disconnect() {
            disconnects++;
            stream.cancel();
        }

        public void start() {
            starts++;
        }

        public void stop() {
            stops++;
            stream.cancel();
        }

        public SourceStream[] getStreams() {
            return new SourceStream[] { stream };
        }

        public Control[] getControls() {
            return new Control[0];
        }

        public Control getControl(String controlType) {
            return null;
        }

        void awaitRead(long milliseconds) throws InterruptedException {
            stream.awaitRead(milliseconds);
        }

        private final class CancelStream implements SourceStream {
            private boolean entered;
            private boolean cancelled;

            synchronized void cancel() {
                cancelled = true;
                notifyAll();
            }

            synchronized void awaitRead(long milliseconds)
                    throws InterruptedException {
                long deadline = System.currentTimeMillis() + milliseconds;
                while (!entered) {
                    long remaining = deadline - System.currentTimeMillis();
                    if (remaining <= 0L) {
                        throw new IllegalStateException("read did not start");
                    }
                    wait(remaining);
                }
            }

            public ContentDescriptor getContentDescriptor() {
                return descriptor;
            }

            public long getContentLength() {
                return -1L;
            }

            public int read(byte[] buffer, int offset, int length)
                    throws IOException {
                synchronized (this) {
                    if (starts != 1) {
                        throw new RuntimeException(
                                "cancel stream read before start");
                    }
                    entered = true;
                    notifyAll();
                    while (!cancelled) {
                        try {
                            wait();
                        } catch (InterruptedException expected) {
                        }
                    }
                }
                throw new IOException("cancelled");
            }

            public int getTransferSize() {
                return -1;
            }

            public long seek(long where) {
                return 0L;
            }

            public long tell() {
                return 0L;
            }

            public int getSeekType() {
                return NOT_SEEKABLE;
            }

            public Control[] getControls() {
                return new Control[0];
            }

            public Control getControl(String controlType) {
                return null;
            }
        }
    }

    protected void pauseApp() {
    }

    protected void destroyApp(boolean unconditional) {
    }
}
