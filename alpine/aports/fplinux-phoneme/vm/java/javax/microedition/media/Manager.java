/* SPDX-License-Identifier: GPL-2.0-only */
package javax.microedition.media;

import com.sun.cldchi.jvm.JVM;
import java.io.IOException;
import java.io.InputStream;
import javax.microedition.io.Connection;
import javax.microedition.io.Connector;
import javax.microedition.io.HttpConnection;
import javax.microedition.io.InputConnection;
import javax.microedition.media.protocol.ContentDescriptor;
import javax.microedition.media.protocol.DataSource;
import javax.microedition.media.protocol.SourceStream;
import org.fplinux.phoneme.media.PlatformPlayer;

/** Entry points for the MIDP sound subset. */
public final class Manager {
    public static final String TONE_DEVICE_LOCATOR = "device://tone";

    private Manager() {
    }

    /** Returns the shared time base used by players. */
    public static TimeBase getSystemTimeBase() {
        return SystemTimeBase.INSTANCE;
    }

    public static String[] getSupportedContentTypes(String protocol) {
        if (protocol == null || "http".equalsIgnoreCase(protocol) ||
            "https".equalsIgnoreCase(protocol)) {
            return new String[] { "audio/x-wav", "audio/wav", "audio/midi",
                "audio/x-midi", "audio/mpeg", "audio/amr", "audio/x-tone-seq" };
        }
        if ("file".equalsIgnoreCase(protocol)) {
            return new String[] { "audio/x-wav", "audio/wav", "audio/midi",
                "audio/x-midi", "audio/mpeg", "audio/amr" };
        }
        if ("device".equalsIgnoreCase(protocol)) {
            return new String[] { "audio/x-tone-seq" };
        }
        return new String[0];
    }

    public static String[] getSupportedProtocols(String type) {
        if (type == null) {
            return new String[] { "device", "file", "http", "https" };
        }
        if ("audio/x-tone-seq".equalsIgnoreCase(type)) {
            return new String[] { "device", "http", "https" };
        }
        String[] types = getSupportedContentTypes("file");
        for (int i = 0; i < types.length; i++) {
            if (types[i].equalsIgnoreCase(type)) {
                return new String[] { "file", "http", "https" };
            }
        }
        return new String[0];
    }

    public static Player createPlayer(String locator)
            throws IOException, MediaException {
        if (locator == null) {
            throw new IllegalArgumentException("null locator");
        }
        if (TONE_DEVICE_LOCATOR.equals(locator)) {
            return new PlatformPlayer(null, "audio/x-tone-seq");
        }
        int colon = locator.indexOf(':');
        String scheme = colon < 0 ? "" : locator.substring(0, colon).toLowerCase();
        if (!"file".equals(scheme) && !"http".equals(scheme) &&
            !"https".equals(scheme)) {
            throw new MediaException("Unsupported media locator");
        }
        Connection connection = Connector.open(scheme + locator.substring(colon), Connector.READ);
        InputStream input = null;
        try {
            String type = null;
            if (connection instanceof HttpConnection) {
                HttpConnection http = (HttpConnection)connection;
                int status = http.getResponseCode();
                if (status < 200 || status >= 300) {
                    throw new IOException("HTTP status " + status);
                }
                type = http.getType();
                if (type != null) {
                    int parameters = type.indexOf(';');
                    String base = (parameters < 0 ? type : type.substring(0, parameters)).trim();
                    if (base.length() == 0 || "application/octet-stream".equalsIgnoreCase(base)) {
                        type = null;
                    }
                }
            }
            input = ((InputConnection)connection).openInputStream();
            PlatformPlayer player = new PlatformPlayer(new LocatorInput(input, connection), type, true);
            input = null;
            connection = null;
            return player;
        } finally {
            if (input != null) {
                try { input.close(); } catch (IOException ignored) {}
            }
            if (connection != null) {
                try { connection.close(); } catch (IOException ignored) {}
            }
        }
    }

    /**
     * Creates a Player that reads media from a DataSource. The first stream
     * supplies the data; the source is started on the first read and stopped
     * and disconnected when the Player closes it.
     */
    public static Player createPlayer(DataSource source)
            throws IOException, MediaException {
        if (source == null) {
            throw new IllegalArgumentException("null source");
        }
        boolean connected = false;
        boolean handedOff = false;
        try {
            SourceStream[] streams;
            try {
                streams = source.getStreams();
            } catch (IllegalStateException notConnected) {
                source.connect();
                connected = true;
                streams = source.getStreams();
            }
            if (streams == null || streams.length == 0 || streams[0] == null) {
                throw new MediaException("DataSource has no streams");
            }
            SourceStream stream = streams[0];
            String type = source.getContentType();
            if (type == null) {
                ContentDescriptor descriptor = stream.getContentDescriptor();
                if (descriptor != null) {
                    type = descriptor.getContentType();
                }
            }
            Player player = new PlatformPlayer(
                    new DataSourceInput(source, stream), type, true);
            handedOff = true;
            return player;
        } finally {
            if (!handedOff && connected) {
                // Preserve the original failure; a second cleanup error must
                // not replace it.
                try {
                    source.disconnect();
                } catch (RuntimeException ignored) {
                }
            }
        }
    }

    private static final class DataSourceInput extends InputStream {
        private final Object lock = new Object();
        private final DataSource source;
        private final SourceStream stream;
        private boolean started;
        private boolean closed;
        private boolean disconnected;

        DataSourceInput(DataSource source, SourceStream stream) {
            this.source = source;
            this.stream = stream;
        }

        private void checkOpen() throws IOException {
            synchronized (lock) {
                if (closed) {
                    throw new IOException("Media source is closed");
                }
            }
        }

        private void ensureStarted() throws IOException {
            synchronized (lock) {
                if (closed) {
                    throw new IOException("Media source is closed");
                }
                if (!started) {
                    source.start();
                    started = true;
                }
            }
        }

        public int read() throws IOException {
            byte[] one = new byte[1];
            int count = read(one, 0, 1);
            return count < 0 ? -1 : one[0] & 0xff;
        }

        public int read(byte[] buffer, int offset, int length)
                throws IOException {
            if (buffer == null) {
                throw new NullPointerException("null buffer");
            }
            if (offset < 0 || length < 0 || length > buffer.length - offset) {
                throw new IndexOutOfBoundsException("Invalid buffer range");
            }
            checkOpen();
            if (length == 0) {
                return 0;
            }
            ensureStarted();
            int count = stream.read(buffer, offset, length);
            if (count == 0) {
                // A positive-length read must return data, EOF or throw.
                throw new IOException("Media stream made no progress");
            }
            return count;
        }

        public void close() {
            boolean doDisconnect = false;
            synchronized (lock) {
                if (closed) {
                    return;
                }
                closed = true;
                if (started) {
                    try {
                        source.stop();
                    } catch (IOException ignored) {
                    } finally {
                        started = false;
                    }
                }
                if (!disconnected) {
                    disconnected = true;
                    doDisconnect = true;
                }
            }
            if (doDisconnect) {
                try {
                    source.disconnect();
                } catch (RuntimeException ignored) {
                }
            }
        }
    }

    private static final class LocatorInput extends InputStream {
        private InputStream input;
        private Connection connection;

        LocatorInput(InputStream input, Connection connection) {
            this.input = input;
            this.connection = connection;
        }

        public int read() throws IOException {
            InputStream current = currentInput();
            return current.read();
        }

        public int read(byte[] bytes, int offset, int length) throws IOException {
            InputStream current = currentInput();
            return current.read(bytes, offset, length);
        }

        private synchronized InputStream currentInput() throws IOException {
            InputStream current = input;
            if (current == null) {
                throw new IOException("Audio source is closed");
            }
            return current;
        }

        public void close() throws IOException {
            InputStream oldInput;
            Connection oldConnection;
            synchronized (this) {
                oldInput = input;
                oldConnection = connection;
                input = null;
                connection = null;
            }
            try {
                if (oldInput != null) {
                    oldInput.close();
                }
            } finally {
                if (oldConnection != null) {
                    oldConnection.close();
                }
            }
        }
    }

    public static Player createPlayer(InputStream stream, String type)
            throws IOException, MediaException {
        if (stream == null) {
            throw new IllegalArgumentException("null stream");
        }
        return new PlatformPlayer(stream, type);
    }

    public static void playTone(int note, int duration, int volume)
            throws MediaException {
        if (note < 0 || note > 127 || duration <= 0) {
            throw new IllegalArgumentException("Invalid tone");
        }
        PlatformPlayer.playTone(note, duration, volume);
    }

    private static final class SystemTimeBase implements TimeBase {
        private static final TimeBase INSTANCE = new SystemTimeBase();
        private final long originMillis = JVM.monotonicTimeMillis();

        public long getTime() {
            return (JVM.monotonicTimeMillis() - originMillis) * 1000L;
        }
    }
}
