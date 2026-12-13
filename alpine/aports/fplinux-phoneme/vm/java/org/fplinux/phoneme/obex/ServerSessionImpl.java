package org.fplinux.phoneme.obex;

import javax.obex.*;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.Vector;
import javax.microedition.io.Connection;
import javax.microedition.io.StreamConnection;
import org.fplinux.phoneme.bluetooth.Bcc;
import org.fplinux.phoneme.bluetooth.BccEndpoint;
import org.fplinux.phoneme.bluetooth.BccState;
import org.fplinux.phoneme.bluetooth.BluetoothConnections;
import org.fplinux.phoneme.bluetooth.BluetoothLink;
import org.fplinux.phoneme.bluetooth.BluetoothPeer;
import org.fplinux.phoneme.bluetooth.BluetoothSecurity;

/**
 * One accepted inbound OBEX session over a StreamConnection.
 *
 * The accepted session owns its transport independently of the notifier.
 * Requests are processed synchronously in a private session thread.
 */
final class ServerSessionImpl implements Connection, BluetoothSecurity, BccEndpoint {

    private static final int RESPONSE_CONTINUE = 0x90;
    private static final int RESPONSE_OK = 0xA0;
    private static final int CONNECT_FAILED = 0;
    private static final int CONNECT_OK = 1;
    private static final int CONNECT_RETRY = 2;

    private final StreamConnection connection;
    private final BluetoothLink link;
    private final InputStream input;
    private final OutputStream output;
    private final int localMax;
    private final int receiveMax;
    private final ServerRequestHandler handler;
    private final Authenticator authenticator;
    private final ObexAuthSession auth;
    private final HeaderSetLifetime lifetime = new HeaderSetLifetime();
    private final long connectionID;

    private volatile boolean closed;
    private volatile int sendMax;
    private long activeConnectionID;
    private boolean connected;
    private boolean finished;
    private boolean registered;
    private final BccState bccState = new BccState();
    private Thread thread;

    ServerSessionImpl(StreamConnection connection, int localMax,
            ServerRequestHandler handler, Authenticator auth, long connectionID)
            throws IOException {
        this(connection, localMax, handler, auth, connectionID,
                new ObexAuthNative());
    }

    ServerSessionImpl(StreamConnection connection, int localMax,
            ServerRequestHandler handler, Authenticator auth, long connectionID,
            ObexAuthPrimitive primitive) throws IOException {
        if (connection == null) {
            throw new NullPointerException("connection");
        }
        this.connection = connection;
        this.link = connection instanceof BluetoothLink ?
                (BluetoothLink) connection : null;
        this.localMax = localMax;
        this.receiveMax = localMax;
        this.sendMax = localMax;
        this.handler = handler;
        this.authenticator = auth;
        this.connectionID = connectionID;
        this.activeConnectionID = connectionID;
        InputStream openedInput = null;
        OutputStream openedOutput = null;
        ObexAuthSession openedAuth = null;
        boolean ready = false;
        try {
            openedAuth = new ObexAuthSession(primitive, auth, handler);
            openedInput = connection.openInputStream();
            openedOutput = connection.openOutputStream();
            ready = true;
        } finally {
            if (!ready) {
                closeQuietly(openedInput);
                closeQuietly(openedOutput);
                // The accepted connection is owned by the notifier until
                // this constructor returns; only streams opened here are
                // closed on failure.
            }
        }
        this.auth = openedAuth;
        this.input = openedInput;
        this.output = openedOutput;
    }

    private static void closeQuietly(InputStream stream) {
        if (stream == null) {
            return;
        }
        try {
            stream.close();
        } catch (IOException ignored) {
            // Preserve the construction failure.
        }
    }

    private static void closeQuietly(OutputStream stream) {
        if (stream == null) {
            return;
        }
        try {
            stream.close();
        } catch (IOException ignored) {
            // Preserve the construction failure.
        }
    }

    void closeBeforeStart() {
        boolean doClose;
        synchronized (this) {
            doClose = !closed;
            closed = true;
        }
        if (doClose) {
            closeTransport();
        }
        synchronized (this) {
            finished = true;
            notifyAll();
        }
    }

    void start() {
        start(new Thread(new Runnable() {
            public void run() {
                runSession();
            }
        }, "obex-server-session-" + connectionID));
    }

    /**
     * Starts a prepared session thread. A failed start closes the session's
     * streams and connection and rethrows the original failure; the caller
     * must not close the accepted transport a second time.
     */
    void start(Thread created) {
        if (created == null) {
            throw new NullPointerException("thread");
        }
        thread = created;
        try {
            created.start();
        } catch (RuntimeException failure) {
            closeAfterStartFailure();
            throw failure;
        } catch (Error failure) {
            closeAfterStartFailure();
            throw failure;
        }
    }

    private void closeAfterStartFailure() {
        try {
            close();
        } catch (IOException ignored) {
            // Preserve the thread-start failure.
        }
    }

    public void close() throws IOException {
        if (closed) {
            return;
        }
        closed = true;
        closeTransport();
        synchronized (this) {
            finished = true;
            notifyAll();
        }
    }

    public String remoteAddress() throws IOException {
        return transportPeer().remoteAddress();
    }

    public BccState bccState() {
        return bccState;
    }

    void registerForHandoff() {
        if (!registered && link != null) {
            BluetoothConnections.register(this);
            registered = true;
        }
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
        return true;
    }

    private BluetoothPeer transportPeer() throws IOException {
        if (connection instanceof BluetoothPeer) {
            return (BluetoothPeer) connection;
        }
        throw new IOException("OBEX transport is not a Bluetooth connection");
    }

    boolean awaitFinished(long timeoutMillis) throws InterruptedException {
        long deadline = System.currentTimeMillis() + timeoutMillis;
        synchronized (this) {
            while (!finished) {
                long remaining = deadline - System.currentTimeMillis();
                if (remaining <= 0L) {
                    return false;
                }
                wait(remaining);
            }
            return true;
        }
    }

    int getSendMax() {
        return sendMax;
    }

    int getReceiveMax() {
        return receiveMax;
    }

    HeaderSetLifetime getHeaderSetLifetime() {
        return lifetime;
    }

    long getConnectionID() {
        return connectionID;
    }

    ServerRequestHandler getHandler() {
        return handler;
    }

    Authenticator getAuthenticator() {
        return authenticator;
    }

    boolean isClosed() {
        return closed;
    }

    HeaderSetImpl makeRequestSet(ObexPacket packet) throws IOException {
        HeaderSetImpl request = new HeaderSetImpl(HeaderSetImpl.MODE_SERVER,
                lifetime);
        request.importPacket(packet);
        return request;
    }

    ObexPacket readRequest() throws IOException {
        if (closed) {
            throw new IOException("OBEX server session is closed");
        }
        ObexPacket packet = ObexPacket.read(input, receiveMax, false);
        if (packet == null) {
            throw new IOException("OBEX client closed the connection");
        }
        return packet;
    }

    boolean validateConnectionId(ObexPacket packet) throws IOException {
        ObexHeader header = packet.getHeader(0xCB);
        if (packet.getHeader(HeaderSet.TARGET) != null
                && header != null) {
            sendResponse(ResponseCodes.OBEX_HTTP_BAD_REQUEST, null);
            return false;
        }
        if (header == null) {
            return true;
        }
        byte[] value = header.getValue();
        if (value.length != 4) {
            sendResponse(ResponseCodes.OBEX_HTTP_BAD_REQUEST, null);
            return false;
        }
        long received = ((long) (value[0] & 0xFF) << 24)
                | ((long) (value[1] & 0xFF) << 16)
                | ((long) (value[2] & 0xFF) << 8)
                | (value[3] & 0xFF);
        if (activeConnectionID != -1L && received != activeConnectionID) {
            sendResponse(ResponseCodes.OBEX_HTTP_BAD_REQUEST, null);
            return false;
        }
        return true;
    }

    int pendingReplyAuthLength() {
        return auth.pendingReplyAuthLength();
    }

    boolean isReadOnly() {
        return auth.isReadOnly();
    }

    boolean hasPendingAuthChallenge() {
        return auth.hasChallengeSent();
    }

    Vector encodeHeaders(HeaderSetImpl headers) throws IOException {
        byte[] nonce = headers == null ? null : auth.nonceFor(headers);
        try {
            return headers == null ? new Vector()
                    : headers.toObexHeaders(nonce);
        } catch (IOException e) {
            auth.rollbackChallenge();
            throw e;
        }
    }

    private void appendReplyAuth(Vector encoded) {
        if (auth.isReplyHeld()) {
            return;
        }
        byte[] replyAuth = auth.takeReplyResponse();
        if (replyAuth != null) {
            encoded.addElement(new ObexHeader(ObexHeader.AUTH_RESPONSE,
                    replyAuth));
        }
    }

    void sendResponse(int code, HeaderSetImpl headers) throws IOException {
        sendEncodedResponse(code, encodeHeaders(headers));
    }

    void sendEncodedResponse(int code, Vector headers) throws IOException {
        sendEncodedResponse(code, headers, 0, null);
    }

    void sendResponse(int code, HeaderSetImpl headers, int bodyId, byte[] body)
            throws IOException {
        sendEncodedResponse(code, encodeHeaders(headers), bodyId, body);
    }

    boolean sendEncodedResponse(int code, Vector headers, int bodyId,
            byte[] body) throws IOException {
        if (closed) {
            throw new IOException("OBEX server session is closed");
        }
        Vector encoded = headers == null ? new Vector() : headers;
        appendReplyAuth(encoded);
        int bodyLength = bodyId == 0 ? 0 : 3 + (body == null ? 0 : body.length);
        if (3 + ObexClientPackets.encodedLength(encoded) + bodyLength
                > sendMax) {
            auth.rollbackChallenge();
            sendOverflowResponse();
            return false;
        }
        ObexPacket packet = ObexPacket.response(code, null, null);
        ObexClientPackets.add(packet, encoded, -1L, false);
        if (bodyId != 0 && body != null) {
            packet.addRawHeader(bodyId, body);
        }
        writePacket(packet);
        return true;
    }

    void sendContinue(HeaderSetImpl headers) throws IOException {
        sendEncodedContinue(encodeHeaders(headers));
    }

    void sendEncodedContinue(Vector headers) throws IOException {
        sendEncodedResponse(RESPONSE_CONTINUE, headers);
    }

    private void sendOverflowResponse() throws IOException {
        writePacket(ObexPacket.response(ResponseCodes.OBEX_HTTP_REQ_TOO_LARGE,
                null, null));
    }

    /*
     * SETPATH and DELETE replies may carry text headers whose encoded value
     * cannot fit the two-byte OBEX header length. The size failure is raised
     * by the normal header encoding path; answer with request-too-large
     * instead of ending the session. Other encoding and transport failures
     * still propagate.
     */
    private void sendReply(int code, HeaderSetImpl reply) throws IOException {
        try {
            sendResponse(code, reply);
        } catch (ObexHeaderSizeException e) {
            sendOverflowResponse();
        }
    }

    void sendConnectResponse(int code, HeaderSetImpl headers)
            throws IOException {
        sendConnectResponse(code, headers, null);
    }

    void sendConnectResponse(int code, HeaderSetImpl headers,
            byte[] challenge) throws IOException {
        Vector encoded = encodeHeaders(headers);
        appendReplyAuth(encoded);
        if (challenge != null) {
            encoded.addElement(new ObexHeader(ObexHeader.AUTH_CHALLENGE,
                    challenge));
        }
        boolean target = ObexClientPackets.containsHeader(encoded,
                HeaderSet.TARGET);
        boolean includeId = !target && activeConnectionID != -1L;
        int fixed = 4 + (includeId ? 5 : 0);
        if (3 + fixed + ObexClientPackets.encodedLength(encoded) > sendMax) {
            auth.rollbackChallenge();
            writePacket(ObexPacket.connectResponse(
                    ResponseCodes.OBEX_HTTP_REQ_TOO_LARGE, receiveMax, null,
                    null));
            throw new IOException("CONNECT reply headers exceed the peer "
                    + "packet size");
        }
        ObexPacket packet = ObexPacket.connectResponse(code, receiveMax, null,
                null);
        ObexClientPackets.add(packet, encoded, activeConnectionID, includeId);
        writePacket(packet);
    }

    private void writePacket(ObexPacket packet) throws IOException {
        byte[] bytes;
        try {
            bytes = packet.encode(sendMax);
        } catch (IOException e) {
            auth.rollbackChallenge();
            throw e;
        }
        try {
            output.write(bytes);
            output.flush();
        } catch (IOException e) {
            auth.rollbackChallenge();
            throw e;
        }
        auth.commitChallenge();
    }

    private void runSession() {
        try {
            boolean connected = false;
            while (!closed) {
                ObexPacket packet = readRequest();
                if (!connected) {
                    if (packet.getCode() != ObexPacket.OP_CONNECT) {
                        sendResponse(ResponseCodes.OBEX_HTTP_BAD_REQUEST,
                                null);
                        return;
                    }
                    int connectResult = handleConnect(packet);
                    if (connectResult == CONNECT_OK) {
                        connected = true;
                        continue;
                    }
                    if (connectResult == CONNECT_RETRY) {
                        continue;
                    }
                    return;
                }
                if (!validateConnectionId(packet)) {
                    continue;
                }
                if (packet.getCode() == ObexPacket.OP_DISCONNECT) {
                    if (handleDisconnect(packet)) {
                        connected = false;
                    }
                    continue;
                }
                int code = packet.getCode();
                if (code == ObexPacket.OP_SETPATH) {
                    handleSetPath(packet);
                } else if (code == ObexPacket.OP_PUT
                        || code == ObexPacket.OP_PUT_FINAL) {
                    handlePut(packet);
                } else if (code == ObexPacket.OP_GET
                        || code == ObexPacket.OP_GET_FINAL) {
                    handleGet(packet);
                } else if (code == ObexPacket.OP_ABORT) {
                    handleAbortIdle(packet);
                } else {
                    sendResponse(ResponseCodes.OBEX_HTTP_NOT_IMPLEMENTED,
                            null);
                }
            }
        } catch (IOException e) {
            // A transport or protocol failure closes only this session.
        } catch (RuntimeException e) {
            // Handler callback failure: fail the accepted session cleanly.
        } finally {
            synchronized (this) {
                finished = true;
                notifyAll();
            }
            closeQuietly();
        }
    }

    private int handleConnect(ObexPacket packet) throws IOException {
        sendMax = packet.getMaxPacket();
        HeaderSetImpl request = makeRequestSet(packet);
        if (request.getHeader(HeaderSet.TARGET) != null
                && packet.getHeader(ObexHeader.CONNECTION_ID) != null) {
            sendConnectResponse(ResponseCodes.OBEX_HTTP_BAD_REQUEST, null);
            return CONNECT_FAILED;
        }
        try {
            if (!auth.handleRequest(request)) {
                auth.dropReplyResponse();
                sendConnectResponse(ResponseCodes.OBEX_HTTP_UNAUTHORIZED,
                        null, auth.reissueChallenge());
                return CONNECT_RETRY;
            }
        } catch (IOException e) {
            sendConnectResponse(ResponseCodes.OBEX_HTTP_UNAUTHORIZED, null);
            return CONNECT_RETRY;
        }
        HeaderSetImpl reply = new HeaderSetImpl(HeaderSetImpl.MODE_SERVER,
                lifetime);
        activeConnectionID = connectionID;
        handler.setConnectionID(activeConnectionID);
        int code;
        try {
            code = validateResponseCode(handler.onConnect(request, reply));
        } catch (RuntimeException e) {
            code = ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
        }
        if (code != RESPONSE_OK) {
            if (code == ResponseCodes.OBEX_HTTP_UNAUTHORIZED
                    && reply.hasPendingAuthenticationChallenge()) {
                auth.holdReplyResponse();
                sendConnectResponse(code, reply);
                auth.releaseReplyResponse();
                return CONNECT_RETRY;
            }
            auth.dropReplyResponse();
            sendConnectResponse(code, reply);
            return CONNECT_FAILED;
        }
        sendMax = packet.getMaxPacket();
        Object target = request.getHeader(HeaderSet.TARGET);
        if (target != null && reply.getHeader(HeaderSet.WHO) == null) {
            reply.setHeader(HeaderSet.WHO, target);
        }
        activeConnectionID = handler.getConnectionID();
        sendConnectResponse(RESPONSE_OK, reply);
        return CONNECT_OK;
    }

    private boolean handleAuthRequest(HeaderSetImpl request)
            throws IOException {
        auth.clearRepeatScope();
        try {
            if (!auth.handleRequest(request)) {
                Vector encoded = new Vector();
                byte[] challenge = auth.reissueChallenge();
                if (challenge != null) {
                    encoded.addElement(new ObexHeader(ObexHeader.AUTH_CHALLENGE,
                            challenge));
                }
                sendEncodedResponse(ResponseCodes.OBEX_HTTP_UNAUTHORIZED,
                        encoded);
                return false;
            }
            return true;
        } catch (IOException e) {
            sendResponse(ResponseCodes.OBEX_HTTP_UNAUTHORIZED, null);
            return false;
        }
    }

    boolean handleAuthPacket(ObexPacket packet) throws IOException {
        HeaderSetImpl request = new HeaderSetImpl(HeaderSetImpl.MODE_SERVER,
                lifetime);
        request.importPacket(packet);
        return handleAuthRequest(request);
    }

    private boolean handleDisconnect(ObexPacket packet) throws IOException {
        auth.clearRepeatScope();
        HeaderSetImpl request = makeRequestSet(packet);
        if (!handleAuthRequest(request)) {
            return false;
        }
        HeaderSetImpl reply = new HeaderSetImpl(HeaderSetImpl.MODE_SERVER,
                lifetime);
        try {
            handler.onDisconnect(request, reply);
        } catch (RuntimeException e) {
            // The disconnect still completes; the session is ending.
        }
        Vector encoded = reply.toObexHeaders(null);
        int pendingAuth = auth.pendingReplyAuthLength();
        if (3 + ObexClientPackets.encodedLength(encoded) + pendingAuth
                > sendMax) {
            // Include the pending Auth Response in the overflow reply so the
            // client can close its challenge state, but keep the OBEX
            // connection, its ID and its read-only permission alive.
            sendEncodedResponse(ResponseCodes.OBEX_HTTP_REQ_TOO_LARGE,
                    new Vector());
            return false;
        }
        if (!sendEncodedResponse(RESPONSE_OK, encoded, 0, null)) {
            return false;
        }
        auth.resetConnection();
        handler.setConnectionID(-1L);
        return true;
    }

    private void handleSetPath(ObexPacket packet) throws IOException {
        HeaderSetImpl request = makeRequestSet(packet);
        if (!handleAuthRequest(request)) {
            return;
        }
        if (auth.isReadOnly()) {
            sendResponse(ResponseCodes.OBEX_HTTP_FORBIDDEN, null);
            return;
        }
        HeaderSetImpl reply = new HeaderSetImpl(HeaderSetImpl.MODE_SERVER,
                lifetime);
        boolean backup = (packet.getFlags() & 0x01) != 0;
        boolean create = (packet.getFlags() & 0x02) == 0;
        int code;
        try {
            code = validateResponseCode(handler.onSetPath(request, reply,
                    backup, create));
        } catch (RuntimeException e) {
            code = ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
        }
        sendReply(code, reply);
    }

    private void handlePut(ObexPacket packet) throws IOException {
        HeaderSetImpl request = new HeaderSetImpl(HeaderSetImpl.MODE_SERVER,
                lifetime);
        request.importPacket(packet);
        if (!handleAuthRequest(request)) {
            return;
        }
        if (auth.isReadOnly()) {
            sendResponse(ResponseCodes.OBEX_HTTP_FORBIDDEN, null);
            return;
        }
        ObexPacket current = packet;
        boolean bodyOrEob = hasBodyOrEob(current);
        while (!isFinalPut(current) && !bodyOrEob) {
            sendContinue(null);
            ObexPacket next = readRequest();
            if (!validateConnectionId(next)) {
                return;
            }
            int nextCode = next.getCode();
            if (nextCode == ObexPacket.OP_ABORT) {
                if (!handleAuthRequest(makeRequestSet(next))) {
                    return;
                }
                sendResponse(RESPONSE_OK, null);
                return;
            }
            if (nextCode != ObexPacket.OP_PUT
                    && nextCode != ObexPacket.OP_PUT_FINAL) {
                sendResponse(ResponseCodes.OBEX_HTTP_BAD_REQUEST, null);
                return;
            }
            HeaderSetImpl nextRequest = makeRequestSet(next);
            if (!handleAuthRequest(nextRequest)) {
                return;
            }
            if (auth.isReadOnly()) {
                sendResponse(ResponseCodes.OBEX_HTTP_FORBIDDEN, null);
                return;
            }
            request.importPacket(next);
            bodyOrEob = hasBodyOrEob(next);
            current = next;
        }
        if (isFinalPut(current) && !bodyOrEob) {
            HeaderSetImpl reply = new HeaderSetImpl(HeaderSetImpl.MODE_SERVER,
                    lifetime);
            int code;
            try {
                code = validateResponseCode(handler.onDelete(request, reply));
            } catch (RuntimeException e) {
                code = ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
            }
            sendReply(code, reply);
            return;
        }
        ServerOperationImpl operation = new ServerOperationImpl(this, current,
                false, request);
        int code;
        try {
            code = handler.onPut(operation);
        } catch (RuntimeException e) {
            code = ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
        }
        if (operation.isTruncated()) {
            try {
                sendResponse(ResponseCodes.OBEX_HTTP_INTERNAL_ERROR, null);
            } catch (IOException ignored) {
                // The transport is already failing.
            }
            return;
        }
        if (operation.isFailed() || operation.isAborted()) {
            return;
        }
        if (!operation.isFinalRequest()) {
            try {
                operation.drainToFinal();
            } catch (IOException e) {
                if (operation.isAborted() || operation.isTruncated()
                        || operation.isFailed()) {
                    return;
                }
                throw e;
            }
        }
        if (operation.isFailed() || operation.isAborted()) {
            return;
        }
        operation.finishPut(validateResponseCode(code));
    }

    private void handleGet(ObexPacket packet) throws IOException {
        HeaderSetImpl request = new HeaderSetImpl(HeaderSetImpl.MODE_SERVER,
                lifetime);
        request.importPacket(packet);
        if (!handleAuthRequest(request)) {
            return;
        }
        ObexPacket current = packet;
        while (current.getCode() == ObexPacket.OP_GET
                && !hasBodyOrEob(current)) {
            sendContinue(null);
            ObexPacket next = readRequest();
            if (!validateConnectionId(next)) {
                return;
            }
            int nextCode = next.getCode();
            if (nextCode == ObexPacket.OP_ABORT) {
                if (!handleAuthRequest(makeRequestSet(next))) {
                    return;
                }
                sendResponse(RESPONSE_OK, null);
                return;
            }
            if (nextCode != ObexPacket.OP_GET
                    && nextCode != ObexPacket.OP_GET_FINAL) {
                sendResponse(ResponseCodes.OBEX_HTTP_BAD_REQUEST, null);
                return;
            }
            HeaderSetImpl nextRequest = makeRequestSet(next);
            if (!handleAuthRequest(nextRequest)) {
                return;
            }
            request.importPacket(next);
            current = next;
        }
        ServerOperationImpl operation = new ServerOperationImpl(this, current,
                true, request);
        int code;
        try {
            code = handler.onGet(operation);
        } catch (RuntimeException e) {
            code = ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
        }
        if (operation.isTruncated()) {
            try {
                sendResponse(ResponseCodes.OBEX_HTTP_INTERNAL_ERROR, null);
            } catch (IOException ignored) {
                // The transport is already failing.
            }
            return;
        }
        if (operation.isFailed() || operation.isAborted()) {
            return;
        }
        if (!operation.isFinalRequest()) {
            try {
                operation.drainToFinal();
            } catch (IOException e) {
                if (operation.isAborted() || operation.isTruncated()
                        || operation.isFailed()) {
                    return;
                }
                throw e;
            }
        }
        if (operation.isFailed() || operation.isAborted()) {
            return;
        }
        operation.finishGet(validateResponseCode(code));
    }

    private static boolean hasBodyOrEob(ObexPacket packet) {
        return packet.getHeader(ObexHeader.BODY) != null
                || packet.getHeader(ObexHeader.END_OF_BODY) != null;
    }

    private static boolean isFinalPut(ObexPacket packet) {
        return packet.getCode() == ObexPacket.OP_PUT_FINAL;
    }

    private void handleAbortIdle(ObexPacket packet) throws IOException {
        if (!handleAuthRequest(makeRequestSet(packet))) {
            return;
        }
        sendResponse(ResponseCodes.OBEX_HTTP_BAD_REQUEST, null);
    }

    static int validateResponseCode(int code) {
        switch (code) {
            case ResponseCodes.OBEX_DATABASE_FULL:
            case ResponseCodes.OBEX_DATABASE_LOCKED:
            case ResponseCodes.OBEX_HTTP_ACCEPTED:
            case ResponseCodes.OBEX_HTTP_BAD_GATEWAY:
            case ResponseCodes.OBEX_HTTP_BAD_METHOD:
            case ResponseCodes.OBEX_HTTP_BAD_REQUEST:
            case ResponseCodes.OBEX_HTTP_CONFLICT:
            case ResponseCodes.OBEX_HTTP_CREATED:
            case ResponseCodes.OBEX_HTTP_ENTITY_TOO_LARGE:
            case ResponseCodes.OBEX_HTTP_FORBIDDEN:
            case ResponseCodes.OBEX_HTTP_GATEWAY_TIMEOUT:
            case ResponseCodes.OBEX_HTTP_GONE:
            case ResponseCodes.OBEX_HTTP_INTERNAL_ERROR:
            case ResponseCodes.OBEX_HTTP_LENGTH_REQUIRED:
            case ResponseCodes.OBEX_HTTP_MOVED_PERM:
            case ResponseCodes.OBEX_HTTP_MOVED_TEMP:
            case ResponseCodes.OBEX_HTTP_MULT_CHOICE:
            case ResponseCodes.OBEX_HTTP_NOT_ACCEPTABLE:
            case ResponseCodes.OBEX_HTTP_NOT_AUTHORITATIVE:
            case ResponseCodes.OBEX_HTTP_NOT_FOUND:
            case ResponseCodes.OBEX_HTTP_NOT_IMPLEMENTED:
            case ResponseCodes.OBEX_HTTP_NOT_MODIFIED:
            case ResponseCodes.OBEX_HTTP_NO_CONTENT:
            case ResponseCodes.OBEX_HTTP_OK:
            case ResponseCodes.OBEX_HTTP_PARTIAL:
            case ResponseCodes.OBEX_HTTP_PAYMENT_REQUIRED:
            case ResponseCodes.OBEX_HTTP_PRECON_FAILED:
            case ResponseCodes.OBEX_HTTP_PROXY_AUTH:
            case ResponseCodes.OBEX_HTTP_REQ_TOO_LARGE:
            case ResponseCodes.OBEX_HTTP_RESET:
            case ResponseCodes.OBEX_HTTP_SEE_OTHER:
            case ResponseCodes.OBEX_HTTP_TIMEOUT:
            case ResponseCodes.OBEX_HTTP_UNAUTHORIZED:
            case ResponseCodes.OBEX_HTTP_UNAVAILABLE:
            case ResponseCodes.OBEX_HTTP_UNSUPPORTED_TYPE:
            case ResponseCodes.OBEX_HTTP_USE_PROXY:
            case ResponseCodes.OBEX_HTTP_VERSION:
                return code;
            default:
                return ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
        }
    }

    private void closeQuietly() {
        if (!closed) {
            closed = true;
        }
        closeTransport();
    }

    private void closeTransport() {
        lifetime.close();
        /* No session monitor is held here. Unregister before closing the
         * transport so the registry never sees a half-closed application
         * peer while it holds its own monitor. */
        Bcc.release(this);
        try {
            if (registered) {
                registered = false;
                BluetoothConnections.unregister(this);
            }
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

    private static byte[] u32(long value) {
        return new byte[] {
            (byte) (value >>> 24),
            (byte) (value >>> 16),
            (byte) (value >>> 8),
            (byte) value
        };
    }
}
