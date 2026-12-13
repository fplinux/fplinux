package org.fplinux.phoneme.obex;

import javax.obex.*;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.Vector;
import javax.microedition.io.StreamConnection;
import org.fplinux.phoneme.bluetooth.BluetoothConnections;
import org.fplinux.phoneme.bluetooth.BluetoothLink;
import org.fplinux.phoneme.bluetooth.BluetoothPeer;
import org.fplinux.phoneme.bluetooth.BluetoothSecurity;

/**
 * Concrete client OBEX session over one GCF StreamConnection.
 *
 * The class is package-private. It owns the transport for its lifetime and
 * does not hold a monitor while reading or writing, so a concurrent close can
 * close the connection and wake a blocked peer read.
 */
final class ClientSessionImpl implements ClientSession, BluetoothSecurity {

    static final int TYPE_PUT = 1;
    static final int TYPE_GET = 2;

    private static final int STATE_NEW = 0;
    private static final int STATE_CONNECTING = 1;
    private static final int STATE_CONNECTED = 2;
    private static final int STATE_DISCONNECTED = 3;
    private static final int STATE_FAILED = 4;

    private static final int RESPONSE_OK = 0xA0;

    private final StreamConnection connection;
    private final BluetoothLink link;
    private final InputStream input;
    private final OutputStream output;
    private final int localMax;
    private final int receiveMax;
    private final HeaderSetLifetime lifetime = new HeaderSetLifetime();
    private final ObexAuthSession auth;

    private volatile boolean closed;
    private volatile int sendMax;
    private volatile long connectionID;
    private int state;
    private boolean simpleBusy;
    private OperationImpl activeOperation;
    private volatile Authenticator authenticator;

    ClientSessionImpl(StreamConnection connection, int localMax)
            throws IOException {
        this(connection, localMax, new ObexAuthNative());
    }

    ClientSessionImpl(StreamConnection connection, int localMax,
            ObexAuthPrimitive primitive) throws IOException {
        if (connection == null) {
            throw new NullPointerException("connection");
        }
        this.connection = connection;
        this.link = connection instanceof BluetoothLink ?
                (BluetoothLink) connection : null;
        this.localMax = localMax;
        this.receiveMax = localMax;
        this.sendMax = 255;
        this.connectionID = -1L;
        InputStream openedInput = null;
        OutputStream openedOutput = null;
        ObexAuthSession openedAuth = null;
        boolean ready = false;
        try {
            openedAuth = new ObexAuthSession(primitive, null, null);
            openedInput = connection.openInputStream();
            openedOutput = connection.openOutputStream();
            ready = true;
        } finally {
            if (!ready) {
                closeQuietly(openedInput);
                closeQuietly(openedOutput);
                // The caller owns the connection until this constructor
                // returns; only streams opened here are closed on failure.
            }
        }
        this.auth = openedAuth;
        this.input = openedInput;
        this.output = openedOutput;
        boolean needsRegistration = link != null;
        boolean registered = false;
        try {
            if (needsRegistration) {
                BluetoothConnections.register(this);
                registered = true;
            }
        } finally {
            if (needsRegistration && !registered) {
                closeQuietly(input);
                closeQuietly(output);
            }
        }
    }

    public void setAuthenticator(Authenticator auth) {
        if (auth == null) {
            throw new NullPointerException("auth");
        }
        authenticator = auth;
        this.auth.setAuthenticator(auth);
    }

    public HeaderSet createHeaderSet() {
        return new HeaderSetImpl(HeaderSetImpl.MODE_CLIENT, lifetime, true);
    }

    public void setConnectionID(long id) {
        if (id < 0L || id > 0xFFFFFFFFL) {
            throw new IllegalArgumentException("connection ID out of range");
        }
        connectionID = id;
    }

    public long getConnectionID() {
        return connectionID;
    }

    public HeaderSet connect(HeaderSet headers) throws IOException {
        HeaderSetImpl request = checkHeaders(headers);
        synchronized (this) {
            ensureOpenLocked();
            if (state == STATE_CONNECTED || state == STATE_CONNECTING) {
                throw new IOException("OBEX session is already connected");
            }
            if (simpleBusy || activeOperation != null) {
                throw new IOException("OBEX operation is in progress");
            }
            auth.resetConnection();
            state = STATE_CONNECTING;
            simpleBusy = true;
            sendMax = 255;
        }
        try {
            ObexPacket packet = buildConnectPacket(request);
            ObexPacket response = exchange(packet, true);
            if ((response.getVersion() >> 4) != 1) {
                throw new IOException("unsupported OBEX version");
            }
            HeaderSetImpl reply = makeReply(response);
            if (response.getCode() == RESPONSE_OK) {
                long serverID = reply.getConnectionIDInternal();
                if (serverID >= 0L) {
                    connectionID = serverID;
                }
                sendMax = response.getMaxPacket();
                synchronized (this) {
                    state = STATE_CONNECTED;
                    simpleBusy = false;
                }
                return reply;
            }
            synchronized (this) {
                state = STATE_NEW;
                simpleBusy = false;
                sendMax = 255;
            }
            return reply;
        } catch (ObexLocalException e) {
            synchronized (this) {
                state = STATE_NEW;
                simpleBusy = false;
                sendMax = 255;
            }
            throw e;
        } catch (ObexAuthException e) {
            synchronized (this) {
                state = STATE_NEW;
                simpleBusy = false;
                sendMax = 255;
            }
            throw e;
        } catch (IOException e) {
            synchronized (this) {
                simpleBusy = false;
            }
            failIfOpen();
            throw e;
        }
    }

    public HeaderSet disconnect(HeaderSet headers) throws IOException {
        auth.clearRepeatScope();
        HeaderSetImpl request = checkHeaders(headers);
        beginSimple();
        try {
            ObexPacket packet = ObexPacket.request(ObexPacket.OP_DISCONNECT,
                    null, null);
            buildSimplePacket(packet, request);
            ObexPacket response = exchange(packet, false);
            HeaderSetImpl reply = makeReply(response);
            if (response.getCode() == RESPONSE_OK) {
                synchronized (this) {
                    state = STATE_DISCONNECTED;
                    connectionID = -1L;
                }
                auth.resetConnection();
            }
            return reply;
        } catch (ObexLocalException e) {
            throw e;
        } catch (ObexAuthException e) {
            throw e;
        } catch (IOException e) {
            failIfOpen();
            throw e;
        } finally {
            endSimple();
        }
    }

    public HeaderSet setPath(HeaderSet headers, boolean backup, boolean create)
            throws IOException {
        auth.clearRepeatScope();
        HeaderSetImpl request = checkHeaders(headers);
        beginSimple();
        try {
            ObexPacket packet = ObexPacket.setPathRequest(backup, create,
                    null, null);
            buildSimplePacket(packet, request);
            return executeSimple(packet);
        } catch (ObexLocalException e) {
            throw e;
        } catch (ObexAuthException e) {
            throw e;
        } catch (IOException e) {
            failIfOpen();
            throw e;
        } finally {
            endSimple();
        }
    }

    public HeaderSet delete(HeaderSet headers) throws IOException {
        auth.clearRepeatScope();
        HeaderSetImpl request = checkHeaders(headers);
        beginSimple();
        try {
            ObexPacket packet = ObexPacket.request(ObexPacket.OP_PUT_FINAL,
                    null, null);
            buildSimplePacket(packet, request);
            return executeSimple(packet);
        } catch (ObexLocalException e) {
            throw e;
        } catch (ObexAuthException e) {
            throw e;
        } catch (IOException e) {
            failIfOpen();
            throw e;
        } finally {
            endSimple();
        }
    }

    public Operation get(HeaderSet headers) throws IOException {
        return startOperation(TYPE_GET, checkHeaders(headers));
    }

    public Operation put(HeaderSet headers) throws IOException {
        return startOperation(TYPE_PUT, checkHeaders(headers));
    }

    private Operation startOperation(int type, HeaderSetImpl request)
            throws IOException {
        auth.clearRepeatScope();
        OperationImpl operation;
        synchronized (this) {
            ensureOpenLocked();
            if (state != STATE_CONNECTED) {
                throw new IOException("OBEX session is not connected");
            }
            if (activeOperation != null || simpleBusy) {
                throw new IOException("OBEX operation is in progress");
            }
            operation = new OperationImpl(this, type);
            activeOperation = operation;
        }
        try {
            if (type == TYPE_GET) {
                operation.startGet(request);
            } else {
                operation.startPut(request);
            }
            return operation;
        } catch (ObexLocalException e) {
            synchronized (this) {
                if (activeOperation == operation) {
                    activeOperation = null;
                }
            }
            operation.closeFromSession();
            throw e;
        } catch (ObexAuthException e) {
            synchronized (this) {
                if (activeOperation == operation) {
                    activeOperation = null;
                }
            }
            operation.closeFromSession();
            throw e;
        } catch (IOException e) {
            synchronized (this) {
                if (activeOperation == operation) {
                    activeOperation = null;
                }
            }
            operation.closeFromSession();
            failIfOpen();
            throw e;
        }
    }

    private HeaderSet executeSimple(ObexPacket packet) throws IOException {
        ObexPacket response = exchange(packet, false);
        return makeReply(response);
    }

    private ObexPacket exchange(ObexPacket packet, boolean connectResponse)
            throws IOException {
        writePacket(packet);
        ObexPacket response = readPacket(connectResponse);
        if (isContinue(response.getCode())) {
            throw new IOException("unexpected CONTINUE response");
        }
        HeaderSetImpl reply = makeReply(response);
        byte[] authResponse = auth.handleReply(reply);
        if (authResponse != null) {
            if (response.getCode() != ResponseCodes.OBEX_HTTP_UNAUTHORIZED) {
                throw new ObexAuthException("OBEX authentication challenge "
                        + "without an unauthorized response");
            }
            packet.addRawHeader(ObexHeader.AUTH_RESPONSE, authResponse);
            writePacket(packet);
            response = readPacket(connectResponse);
            if (isContinue(response.getCode())) {
                throw new IOException("unexpected CONTINUE response after "
                        + "authentication");
            }
            reply = makeReply(response);
            if (reply.getReceivedAuthChallenge() != null) {
                throw new ObexAuthException("repeated OBEX authentication "
                        + "challenge");
            }
            auth.allowRepeatedResponseFromLastReply();
            auth.handleReply(reply);
            auth.clearRepeatScope();
        }
        return response;
    }

    Vector encodeHeaders(HeaderSetImpl headers) throws IOException {
        byte[] nonce = auth.nonceFor(headers);
        if (headers == null) {
            return new Vector();
        }
        try {
            return headers.toObexHeaders(nonce);
        } catch (IOException e) {
            auth.rollbackChallenge();
            throw e;
        }
    }

    ObexAuthSession getAuth() {
        return auth;
    }

    private void beginSimple() throws IOException {
        synchronized (this) {
            ensureOpenLocked();
            if (state != STATE_CONNECTED) {
                throw new IOException("OBEX session is not connected");
            }
            if (simpleBusy || activeOperation != null) {
                throw new IOException("OBEX operation is in progress");
            }
            simpleBusy = true;
        }
    }

    private void endSimple() {
        synchronized (this) {
            simpleBusy = false;
        }
    }

    private HeaderSetImpl checkHeaders(HeaderSet headers) {
        if (headers == null) {
            return null;
        }
        if (!owns(headers)) {
            throw new IllegalArgumentException("HeaderSet was not created by "
                    + "this OBEX session");
        }
        return (HeaderSetImpl) headers;
    }

    boolean owns(HeaderSet headers) {
        if (!(headers instanceof HeaderSetImpl)) {
            return false;
        }
        HeaderSetImpl impl = (HeaderSetImpl) headers;
        return impl.isApplicationCreated() && impl.usesLifetime(lifetime);
    }

    private ObexPacket buildConnectPacket(HeaderSetImpl headers)
            throws IOException {
        ObexPacket packet = ObexPacket.connectRequest(localMax, null, null);
        Vector encoded = encodeHeaders(headers);
        ObexClientPackets.add(packet, encoded, -1L, false);
        return packet;
    }

    private void buildSimplePacket(ObexPacket packet, HeaderSetImpl headers)
            throws IOException {
        Vector encoded = encodeHeaders(headers);
        boolean target = ObexClientPackets.containsHeader(encoded,
                HeaderSet.TARGET);
        long id = connectionID;
        ObexClientPackets.add(packet, encoded, id, id >= 0L && !target);
    }

    void writePacket(ObexPacket packet) throws IOException {
        if (closed) {
            throw new IOException("OBEX session is closed");
        }
        byte[] bytes;
        try {
            bytes = packet.encode(sendMax);
        } catch (IOException e) {
            auth.rollbackChallenge();
            throw new ObexLocalException(e.getMessage());
        }
        try {
            output.write(bytes);
            output.flush();
        } catch (IOException e) {
            auth.rollbackChallenge();
            throw e;
        }
        auth.commitChallenge();
        if (closed) {
            throw new IOException("OBEX session is closed");
        }
    }

    ObexPacket readPacket(boolean connectResponse) throws IOException {
        if (closed) {
            throw new IOException("OBEX session is closed");
        }
        ObexPacket packet = ObexPacket.read(input, receiveMax,
                connectResponse);
        if (packet == null) {
            throw new IOException("OBEX peer closed the connection");
        }
        if (closed) {
            throw new IOException("OBEX session is closed");
        }
        return packet;
    }

    HeaderSetImpl makeReply(ObexPacket packet) throws IOException {
        HeaderSetImpl reply = new HeaderSetImpl(HeaderSetImpl.MODE_REPLY,
                lifetime);
        reply.importPacket(packet);
        return reply;
    }

    HeaderSetLifetime getHeaderSetLifetime() {
        return lifetime;
    }

    void checkNoAuthentication(HeaderSetImpl reply) throws IOException {
        auth.rejectUnsolicited(reply);
    }

    void operationFinished(OperationImpl operation) {
        auth.clearRepeatScope();
        synchronized (this) {
            if (activeOperation == operation) {
                activeOperation = null;
            }
        }
    }

    void operationFailed(OperationImpl operation, IOException failure) {
        synchronized (this) {
            if (activeOperation == operation) {
                activeOperation = null;
            }
        }
        failIfOpen();
    }

    void closeFromOperation(OperationImpl operation) {
        boolean doClose;
        synchronized (this) {
            if (activeOperation == operation) {
                activeOperation = null;
            }
            doClose = !closed;
            closed = true;
            state = STATE_FAILED;
        }
        if (doClose) {
            closeTransport();
        }
    }

    public void close() throws IOException {
        OperationImpl operation;
        synchronized (this) {
            if (closed) {
                return;
            }
            closed = true;
            state = STATE_FAILED;
            operation = activeOperation;
            activeOperation = null;
        }
        if (operation != null) {
            operation.closeFromSession();
        }
        closeTransport();
    }

    public String remoteAddress() throws IOException {
        return transportPeer().remoteAddress();
    }

    public int linkState() throws IOException {
        if (link == null) {
            throw new IOException("OBEX transport is not a Bluetooth link");
        }
        return link.linkState();
    }

    public int securityHandle() throws IOException {
        if (closed) {
            throw new IOException("OBEX session is closed");
        }
        if (link instanceof BluetoothSecurity) {
            return ((BluetoothSecurity) link).securityHandle();
        }
        throw new IOException("OBEX transport has no Bluetooth security handle");
    }

    public boolean isOpen() {
        if (closed) {
            return false;
        }
        return connection instanceof BluetoothPeer &&
                ((BluetoothPeer) connection).isOpen();
    }

    public boolean serverSide() {
        return false;
    }

    private BluetoothPeer transportPeer() throws IOException {
        if (connection instanceof BluetoothPeer) {
            return (BluetoothPeer) connection;
        }
        throw new IOException("OBEX transport is not a Bluetooth connection");
    }

    private void closeTransport() {
        lifetime.close();
        /* No session monitor is held here. Unregister before closing the
         * transport so the registry never sees a half-closed application
         * peer while it holds its own monitor. */
        try {
            BluetoothConnections.unregister(this);
        } finally {
            try {
                input.close();
            } catch (IOException ignored) {
                // The connection close below is the ownership boundary.
            }
            try {
                output.close();
            } catch (IOException ignored) {
                // The connection close below is the ownership boundary.
            }
            try {
                connection.close();
            } catch (IOException ignored) {
                // Close is best effort and must not mask the original failure.
            }
        }
    }

    private void failIfOpen() {
        boolean doClose;
        synchronized (this) {
            doClose = !closed;
            closed = true;
            state = STATE_FAILED;
        }
        if (doClose) {
            closeTransport();
        }
    }

    private void ensureOpenLocked() throws IOException {
        if (closed) {
            throw new IOException("OBEX session is closed");
        }
    }

    int getSendMax() {
        return sendMax;
    }

    int getReceiveMax() {
        return receiveMax;
    }

    static boolean isContinue(int code) {
        return code == 0x10 || code == 0x90;
    }

    private static void closeQuietly(InputStream stream) {
        if (stream == null) {
            return;
        }
        try {
            stream.close();
        } catch (IOException ignored) {
            // Preserve the original failure.
        }
    }

    private static void closeQuietly(OutputStream stream) {
        if (stream == null) {
            return;
        }
        try {
            stream.close();
        } catch (IOException ignored) {
            // Preserve the original failure.
        }
    }

    private static byte[] u32(long value) {
        return new byte[] {
            (byte) (value >>> 24),
            (byte) (value >>> 16),
            (byte) (value >>> 8),
            (byte) value
        };
    }
}
