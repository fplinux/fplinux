package org.fplinux.phoneme.obex;

import javax.obex.*;

import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InterruptedIOException;
import java.io.OutputStream;
import java.util.Vector;

/**
 * Client-side PUT/GET operation over one ClientSessionImpl.
 *
 * Both operation types expose both streams: the output stream carries the
 * request body and the input stream carries the response body. Complete
 * headers are split only at header boundaries. CONTINUE 0x10 and 0x90 remain
 * internal. getResponseCode never discards already received body data.
 */
final class OperationImpl implements Operation {

    private static final int RESPONSE_OK = 0xA0;

    private final ClientSessionImpl session;
    private final int type;
    private final HeaderSetImpl received;
    private final Object stateLock;
    private final Object writeLock;
    private final Vector bodyChunks;
    private final ByteArrayOutputStream putBuffer;

    private volatile boolean closed;
    private boolean closing;
    private boolean readInProgress;
    private boolean abortPending;
    private boolean abortReaderActive;
    private volatile boolean streamClosePending;
    private boolean responseOwed;
    private ObexPacket abortResponse;
    private IOException abortReadFailure;
    private boolean completed;
    private int finalCode;
    private boolean getFinalSent;

    private long length;
    private String objectType;

    private Vector pendingGetHeaders;
    private int bodyChunkOffset;

    /*
     * One request/output stream and one response/input stream per Operation.
     * A raw or data accessor owns the direction for the rest of the
     * operation; opening either one again fails even after close.
     */
    private OutputStream putStream;
    private boolean outputOpened;

    private InputStream getStream;
    private boolean inputOpened;
    private boolean inputClosed;

    OperationImpl(ClientSessionImpl session, int type) {
        this.session = session;
        this.type = type;
        this.received = new HeaderSetImpl(HeaderSetImpl.MODE_SERVER,
                session.getHeaderSetLifetime());
        this.stateLock = new Object();
        this.writeLock = new Object();
        this.bodyChunks = new Vector();
        this.putBuffer = new ByteArrayOutputStream();
        this.length = -1L;
        this.finalCode = -1;
    }

    void startPut(HeaderSetImpl headers) throws IOException {
        Vector encoded = session.encodeHeaders(headers);
        sendPutHeaders(encoded, true);
    }

    void startGet(HeaderSetImpl headers) throws IOException {
        Vector encoded = session.encodeHeaders(headers);
        Vector packets = split(encoded);
        for (int i = 0; i < packets.size(); i++) {
            ObexPacket packet = ObexPacket.request(ObexPacket.OP_GET, null,
                    null);
            addOrdered(packet, (Vector) packets.elementAt(i));
            ObexPacket response = sendWithAuth(packet);
            processGetResponse(response);
            if (completed) {
                getFinalSent = true;
                return;
            }
        }
    }

    private void sendPutHeaders(Vector encoded, boolean initial)
            throws IOException {
        if (!initial && (encoded == null || encoded.size() == 0)) {
            return;
        }
        Vector packets = split(encoded);
        for (int i = 0; i < packets.size(); i++) {
            ObexPacket packet = ObexPacket.request(ObexPacket.OP_PUT, null,
                    null);
            addOrdered(packet, (Vector) packets.elementAt(i));
            try {
                ObexPacket response = sendWithAuth(packet);
                processPutResponse(response, false);
            } catch (ObexLocalException e) {
                throw e;
            } catch (ObexAuthException e) {
                throw e;
            } catch (IOException e) {
                failTransport(e);
            }
            if (completed) {
                if (!initial) {
                    throw new IOException("OBEX transaction ended while "
                            + "sending headers");
                }
                return;
            }
        }
    }

    private Vector split(Vector headers) throws IOException {
        long id = session.getConnectionID();
        return ObexClientPackets.split(headers, session.getSendMax(), id,
                id >= 0L);
    }

    private void addOrdered(ObexPacket packet, Vector headers) {
        long id = session.getConnectionID();
        ObexClientPackets.add(packet, headers, id, id >= 0L);
    }

    private void send(ObexPacket packet) throws IOException {
        synchronized (writeLock) {
            synchronized (stateLock) {
                if (closed || closing) {
                    throw new IOException("OBEX operation is closing");
                }
                responseOwed = true;
            }
            try {
                session.writePacket(packet);
            } catch (IOException e) {
                synchronized (stateLock) {
                    responseOwed = false;
                }
                throw e;
            }
        }
    }

    private ObexPacket readResponse() throws IOException {
        synchronized (stateLock) {
            /*
             * A close may arm the ABORT handoff before the sending thread
             * reaches readResponse(). That thread must see an interruption,
             * not the generic closing failure that failTransport() would
             * turn into a transport failure.
             */
            if (abortPending) {
                throw abortHandoffFailure();
            }
            if (closed || closing) {
                throw new IOException("OBEX operation is closing");
            }
            if (readInProgress) {
                throw new IOException("concurrent OBEX response read");
            }
            readInProgress = true;
        }
        try {
            while (true) {
                ObexPacket packet;
                try {
                    packet = session.readPacket(false);
                } catch (IOException e) {
                    synchronized (stateLock) {
                        if (abortReaderActive && abortPending) {
                            if (abortReadFailure == null) {
                                abortReadFailure = e;
                            }
                            abortReaderActive = false;
                            stateLock.notifyAll();
                        }
                    }
                    throw e;
                }
                boolean discard = false;
                boolean handoff = false;
                synchronized (stateLock) {
                    if (abortPending && abortReaderActive) {
                        if (responseOwed) {
                            if (packet.getCode() == RESPONSE_OK
                                    && !hasBodyOrEob(packet)) {
                                abortReaderActive = false;
                                abortReadFailure = new IOException(
                                        "OBEX ABORT resynchronization is "
                                        + "ambiguous");
                                handoff = true;
                                stateLock.notifyAll();
                            } else {
                                responseOwed = false;
                                discard = true;
                            }
                        } else {
                            abortReaderActive = false;
                            abortResponse = packet;
                            if (packet.getCode() != RESPONSE_OK) {
                                abortReadFailure = new IOException(
                                        "OBEX ABORT was not confirmed with "
                                        + "OBEX_HTTP_OK");
                            }
                            handoff = true;
                            stateLock.notifyAll();
                        }
                    } else if (abortPending) {
                        throw abortHandoffFailure();
                    } else {
                        responseOwed = false;
                    }
                }
                if (discard) {
                    continue;
                }
                if (handoff) {
                    if (abortReadFailure != null) {
                        throw abortReadFailure;
                    }
                    throw abortHandoffFailure();
                }
                return packet;
            }
        } finally {
            synchronized (stateLock) {
                readInProgress = false;
                stateLock.notifyAll();
            }
        }
    }

    private static boolean hasBodyOrEob(ObexPacket packet) {
        return packet.getHeader(ObexHeader.BODY) != null
                || packet.getHeader(ObexHeader.END_OF_BODY) != null;
    }

    private ObexPacket sendWithAuth(ObexPacket packet) throws IOException {
        try {
            return sendWithAuthExchange(packet);
        } catch (ObexAuthException e) {
            /*
             * A challenge or response carried by an Operation may fail
             * authentication after the packet was sent. The operation and its
             * streams are then terminal even though the transport is reusable.
             */
            failAuthentication();
            throw e;
        }
    }

    private ObexPacket sendWithAuthExchange(ObexPacket packet)
            throws IOException {
        send(packet);
        ObexPacket response = readResponse();
        HeaderSetImpl reply = session.makeReply(response);
        byte[] authResponse = session.getAuth().handleReply(reply);
        if (authResponse != null) {
            if (response.getCode() == 0x90
                    && packet.getCode() == ObexPacket.OP_PUT_FINAL) {
                throw new ObexAuthException("OBEX CONTINUE after final PUT "
                        + "with authentication challenge");
            }
            if (response.getCode() == 0x90 && type == ClientSessionImpl.TYPE_GET) {
                processGetResponse(response);
            } else {
                received.importPacket(response);
            }
            if (response.getCode() == ResponseCodes.OBEX_HTTP_UNAUTHORIZED) {
                packet.addRawHeader(ObexHeader.AUTH_RESPONSE, authResponse);
                send(packet);
            } else if (response.getCode() == 0x90) {
                int opcode;
                if (type == ClientSessionImpl.TYPE_GET) {
                    opcode = packet.getCode() == ObexPacket.OP_GET
                            ? ObexPacket.OP_GET : ObexPacket.OP_GET_FINAL;
                } else {
                    opcode = ObexPacket.OP_PUT;
                }
                ObexPacket authPacket = ObexPacket.request(opcode, null,
                        null);
                addOrdered(authPacket, new Vector());
                authPacket.addRawHeader(ObexHeader.AUTH_RESPONSE, authResponse);
                send(authPacket);
            } else {
                throw new IOException("OBEX authentication challenge without "
                        + "an unauthorized or continue response");
            }
            response = readResponse();
            reply = session.makeReply(response);
            if (reply.getReceivedAuthChallenge() != null) {
                throw new IOException("repeated OBEX authentication "
                        + "challenge");
            }
            session.getAuth().allowRepeatedResponseFromLastReply();
            session.getAuth().handleReply(reply);
            session.getAuth().clearRepeatScope();
        }
        return response;
    }

    private void processPutResponse(ObexPacket response, boolean finalPacket)
            throws IOException {
        received.importPacket(response);
        updateMetadata(response);
        int code = response.getCode();
        if (ClientSessionImpl.isContinue(code)) {
            if (finalPacket) {
                completed = true;
                finalCode = -1;
                throw new IOException("unexpected CONTINUE after final PUT");
            }
            /*
             * A terminal response owns the response body. Intermediate
             * CONTINUE packets must not fill the input queue with data that
             * a later final response would follow.
             */
            completed = false;
            return;
        }
        finalCode = code;
        completed = true;
        enqueueBody(response);
    }

    private void processGetResponse(ObexPacket response) throws IOException {
        received.importPacket(response);
        updateMetadata(response);
        enqueueBody(response);
        int code = response.getCode();
        if (ClientSessionImpl.isContinue(code)) {
            completed = false;
        } else {
            finalCode = code;
            completed = true;
        }
    }

    private void updateMetadata(ObexPacket response) throws IOException {
        ObexHeader lengthHeader = response.getHeader(HeaderSet.LENGTH);
        if (lengthHeader != null) {
            Object value = HeaderCodec.decodeValue(HeaderSet.LENGTH,
                    lengthHeader.getValue());
            length = ((Long) value).longValue();
        }
        ObexHeader typeHeader = response.getHeader(HeaderSet.TYPE);
        if (typeHeader != null) {
            objectType = (String) HeaderCodec.decodeValue(HeaderSet.TYPE,
                    typeHeader.getValue());
        }
    }

    private void enqueueBody(ObexPacket response) {
        Vector headers = response.getHeaders();
        for (int i = 0; i < headers.size(); i++) {
            ObexHeader header = (ObexHeader) headers.elementAt(i);
            if (header.getId() == ObexHeader.BODY
                    || header.getId() == ObexHeader.END_OF_BODY) {
                byte[] chunk = header.getValue();
                if (chunk.length > 0) {
                    bodyChunks.addElement(chunk);
                }
            }
        }
    }

    public String getType() {
        return objectType;
    }

    public String getEncoding() {
        return null;
    }

    public long getLength() {
        return length;
    }

    public InputStream openInputStream() throws IOException {
        return openResponseInput(false);
    }

    public DataInputStream openDataInputStream() throws IOException {
        return (DataInputStream) openResponseInput(true);
    }

    public OutputStream openOutputStream() throws IOException {
        return openRequestBody(false);
    }

    public DataOutputStream openDataOutputStream() throws IOException {
        return (DataOutputStream) openRequestBody(true);
    }

    private InputStream openResponseInput(boolean data) throws IOException {
        ensureOpen();
        if (inputOpened) {
            throw new IOException("OBEX input stream is already open");
        }
        inputOpened = true;
        finishRequest();
        if (getStream == null) {
            getStream = new ResponseInputStream();
        }
        if (data) {
            return new DataInputStream(getStream);
        }
        return getStream;
    }

    private OutputStream openRequestBody(boolean data) throws IOException {
        ensureOpen();
        if (outputOpened) {
            throw new IOException("OBEX output stream is already open");
        }
        if (type == ClientSessionImpl.TYPE_GET) {
            if (getFinalSent || completed) {
                throw new IOException("OBEX GET request has already ended");
            }
            /*
             * Pending headers belong to the request body. Send them before
             * the first body packet, including headers added after the
             * stream was opened.
             */
            outputOpened = true;
            sendPendingGetHeaders();
            if (completed) {
                throw new IOException("OBEX GET request has already ended");
            }
        } else {
            if (completed) {
                throw new IOException("OBEX PUT operation has already ended");
            }
            outputOpened = true;
        }
        putStream = new RequestBodyOutputStream();
        if (data) {
            return new DataOutputStream(putStream);
        }
        return putStream;
    }

    public int getResponseCode() throws IOException {
        ensureOpen();
        if (!completed) {
            finishRequest();
            while (!completed) {
                if (type == ClientSessionImpl.TYPE_GET) {
                    fetchNextGet();
                } else {
                    throw new IOException("OBEX PUT response is not available");
                }
            }
        }
        if (finalCode < 0 || ClientSessionImpl.isContinue(finalCode)) {
            throw new IOException("OBEX final response is not available");
        }
        return finalCode;
    }

    public HeaderSet getReceivedHeaders() throws IOException {
        ensureOpen();
        HeaderSetImpl snapshot = new HeaderSetImpl(HeaderSetImpl.MODE_REPLY,
                session.getHeaderSetLifetime());
        int[] ids = received.getHeaderList();
        if (ids != null) {
            for (int i = 0; i < ids.length; i++) {
                snapshot.setHeader(ids[i], received.getHeader(ids[i]));
            }
        }
        if (completed && finalCode >= 0
                && !ClientSessionImpl.isContinue(finalCode)) {
            snapshot.setResponseCodeInternal(finalCode);
        }
        return snapshot;
    }

    int bufferedBodyChunks() {
        return bodyChunks.size();
    }

    public void sendHeaders(HeaderSet headers) throws IOException {
        ensureOpen();
        if (completed) {
            throw new IOException("OBEX operation has already ended");
        }
        if (headers == null) {
            throw new NullPointerException("headers");
        }
        if (!(headers instanceof HeaderSetImpl)
                || !((HeaderSetImpl) headers).isApplicationCreated()) {
            throw new IllegalArgumentException("HeaderSet was not created by "
                    + "a session or server handler");
        }
        Vector encoded = session.encodeHeaders((HeaderSetImpl) headers);
        if (type == ClientSessionImpl.TYPE_PUT) {
            sendPutHeaders(encoded, false);
            return;
        }
        if (!getFinalSent) {
            split(encoded);
            if (pendingGetHeaders == null) {
                pendingGetHeaders = new Vector();
            }
            for (int i = 0; i < encoded.size(); i++) {
                pendingGetHeaders.addElement(encoded.elementAt(i));
            }
            return;
        }
        if (encoded.size() == 0) {
            return;
        }
        sendGetContinuationHeaders(encoded);
    }

    public void abort() throws IOException {
        abortInternal(false);
    }

    private void abortInternal(boolean streamClose) throws IOException {
        ensureOpen();
        if (completed) {
            throw new IOException("OBEX transaction has already ended");
        }
        boolean reader;
        boolean owed;
        synchronized (stateLock) {
            if (closing) {
                throw new IOException("OBEX operation is already closing");
            }
            closing = true;
            abortPending = true;
            streamClosePending = streamClose;
            reader = readInProgress;
            owed = responseOwed;
            if (reader) {
                abortReaderActive = true;
            }
        }
        try {
            synchronized (writeLock) {
                session.writePacket(ObexPacket.request(ObexPacket.OP_ABORT,
                        null, null));
            }
            ObexPacket response;
            if (reader) {
                long deadline = System.currentTimeMillis() + 2000L;
                synchronized (stateLock) {
                    while (abortReaderActive && !closed) {
                        long remaining = deadline - System.currentTimeMillis();
                        if (remaining <= 0L) {
                            break;
                        }
                        try {
                            stateLock.wait(remaining);
                        } catch (InterruptedException e) {
                            break;
                        }
                    }
                    if (abortReaderActive || closed) {
                        closed = true;
                        session.closeFromOperation(this);
                        throw new IOException("OBEX ABORT did not reach the "
                                + "pending read; transport closed");
                    }
                    if (abortReadFailure != null) {
                        closed = true;
                        session.operationFailed(this, abortReadFailure);
                        throw abortReadFailure;
                    }
                    response = abortResponse;
                }
            } else {
                if (owed) {
                    ObexPacket crossing = session.readPacket(false);
                    if (crossing.getCode() == RESPONSE_OK
                            && !hasBodyOrEob(crossing)) {
                        closed = true;
                        session.closeFromOperation(this);
                        throw new IOException("OBEX ABORT "
                                + "resynchronization is ambiguous");
                    }
                    synchronized (stateLock) {
                        responseOwed = false;
                    }
                }
                response = session.readPacket(false);
            }
            if (response == null || response.getCode() != RESPONSE_OK) {
                IOException failure = new IOException("ABORT was not "
                        + "confirmed");
                closed = true;
                session.operationFailed(this, failure);
                throw new IOException("OBEX ABORT was not confirmed with "
                        + "OBEX_HTTP_OK");
            }
            closed = true;
            completed = true;
            finalCode = response.getCode();
            session.operationFinished(this);
        } catch (IOException e) {
            if (!closed) {
                closed = true;
                session.operationFailed(this, e);
            }
            throw e;
        }
    }

    public void close() throws IOException {
        if (closed) {
            return;
        }
        if (completed) {
            closed = true;
            session.operationFinished(this);
            return;
        }
        if (type == ClientSessionImpl.TYPE_PUT) {
            try {
                finishRequest();
            } catch (ObexLocalException e) {
                throw e;
            } catch (IOException e) {
                closed = true;
                session.operationFailed(this, e);
                throw e;
            }
            closed = true;
            session.operationFinished(this);
            return;
        }
        boolean blocked;
        boolean owed;
        synchronized (stateLock) {
            if (closing) {
                return;
            }
            owed = responseOwed;
            if (readInProgress) {
                blocked = true;
            } else {
                closing = true;
                abortPending = true;
                streamClosePending = true;
                blocked = false;
            }
        }
        if (blocked) {
            abortInternal(true);
            return;
        }
        try {
            closeGetByResync(owed);
        } catch (IOException e) {
            closed = true;
            session.operationFailed(this, e);
            throw e;
        }
        closed = true;
        session.operationFinished(this);
    }

    /**
     * Closes a GET that is not being read. ABORT is sent first so a peer that
     * is waiting for it cannot block the close. The first packet after the
     * request, when one is owed, belongs to the GET and is never accepted as
     * the ABORT confirmation. If it is final the GET is complete and the
     * server may reject the now-idle ABORT; that response is still consumed.
     */
    private void closeGetByResync(boolean owed) throws IOException {
        session.writePacket(ObexPacket.request(ObexPacket.OP_ABORT, null, null));
        boolean finalCrossing = false;
        if (owed) {
            ObexPacket crossing = session.readPacket(false);
            if (crossing == null) {
                throw new IOException("OBEX pending GET response is missing");
            }
            HeaderSetImpl reply = session.makeReply(crossing);
            session.checkNoAuthentication(reply);
            synchronized (stateLock) {
                responseOwed = false;
            }
            if (!ClientSessionImpl.isContinue(crossing.getCode())) {
                received.importPacket(crossing);
                updateMetadata(crossing);
                finalCode = crossing.getCode();
                completed = true;
                finalCrossing = true;
            }
        }
        ObexPacket response = session.readPacket(false);
        if (response == null) {
            throw new IOException("OBEX close ABORT response is missing");
        }
        HeaderSetImpl reply = session.makeReply(response);
        session.checkNoAuthentication(reply);
        if (!finalCrossing && response.getCode() != RESPONSE_OK) {
            throw new IOException("OBEX close ABORT was not confirmed with "
                    + "OBEX_HTTP_OK");
        }
    }

    void closeFromSession() {
        synchronized (stateLock) {
            closing = true;
            closed = true;
        }
    }

    private void sendGetFinal(Vector headers) throws IOException {
        Vector encoded = headers == null ? new Vector() : headers;
        Vector packets = split(encoded);
        for (int i = 0; i < packets.size(); i++) {
            boolean last = i == packets.size() - 1;
            ObexPacket packet = ObexPacket.request(last
                    ? ObexPacket.OP_GET_FINAL : ObexPacket.OP_GET, null, null);
            addOrdered(packet, (Vector) packets.elementAt(i));
            try {
                ObexPacket response = sendWithAuth(packet);
                processGetResponse(response);
            } catch (ObexLocalException e) {
                throw e;
            } catch (ObexAuthException e) {
                throw e;
            } catch (IOException e) {
                failTransport(e);
            }
            if (completed && !last) {
                getFinalSent = true;
                return;
            }
        }
        getFinalSent = true;
    }

    private void sendGetContinuationHeaders(Vector encoded)
            throws IOException {
        Vector packets = split(encoded);
        for (int i = 0; i < packets.size(); i++) {
            ObexPacket packet = ObexPacket.request(ObexPacket.OP_GET_FINAL,
                    null, null);
            addOrdered(packet, (Vector) packets.elementAt(i));
            try {
                ObexPacket response = sendWithAuth(packet);
                processGetResponse(response);
            } catch (ObexLocalException e) {
                throw e;
            } catch (ObexAuthException e) {
                throw e;
            } catch (IOException e) {
                failTransport(e);
            }
            if (completed) {
                return;
            }
        }
    }

    private void fetchNextGet() throws IOException {
        if (completed) {
            return;
        }
        Vector encoded = pendingGetHeaders;
        pendingGetHeaders = null;
        if (encoded == null || encoded.size() == 0) {
            ObexPacket packet = ObexPacket.request(ObexPacket.OP_GET_FINAL,
                    null, null);
            addOrdered(packet, new Vector());
            try {
                ObexPacket response = sendWithAuth(packet);
                processGetResponse(response);
            } catch (ObexLocalException e) {
                throw e;
            } catch (ObexAuthException e) {
                throw e;
            } catch (IOException e) {
                failTransport(e);
            }
            return;
        }
        sendGetContinuationHeaders(encoded);
    }

    private int readResponseBody() throws IOException {
        ensureOpen();
        ensureInputReadable();
        finishRequest();
        while (true) {
            if (bodyChunks.size() > 0) {
                byte[] chunk = (byte[]) bodyChunks.elementAt(0);
                if (bodyChunkOffset < chunk.length) {
                    return chunk[bodyChunkOffset++] & 0xFF;
                }
                bodyChunks.removeElementAt(0);
                bodyChunkOffset = 0;
                continue;
            }
            if (completed) {
                if (isSuccess(finalCode)) {
                    return -1;
                }
                throw new IOException("OBEX "
                        + (type == ClientSessionImpl.TYPE_GET ? "GET" : "PUT")
                        + " failed with response 0x"
                        + Integer.toHexString(finalCode));
            }
            if (type == ClientSessionImpl.TYPE_GET) {
                fetchNextGet();
            } else {
                throw new IOException("OBEX PUT response body is incomplete");
            }
        }
    }

    private int readResponseBody(byte[] buffer, int offset, int count)
            throws IOException {
        checkBounds(buffer, offset, count);
        if (count == 0) {
            return 0;
        }
        int total = 0;
        try {
            int first = readResponseBody();
            if (first < 0) {
                return -1;
            }
            buffer[offset] = (byte) first;
            total = 1;
            while (total < count) {
                int next = readResponseBody();
                if (next < 0) {
                    break;
                }
                buffer[offset + total] = (byte) next;
                total++;
            }
        } catch (InterruptedIOException e) {
            /*
             * CLDC InterruptedIOException reports the bytes already copied
             * into the caller's buffer before the interruption.
             */
            e.bytesTransferred = total;
            throw e;
        }
        return total;
    }

    private void putWrite(int value) throws IOException {
        ensureWritableRequest();
        if (putBuffer.size() >= session.getSendMax()) {
            flushPut(false);
        }
        putBuffer.write(value);
    }

    private void putWrite(byte[] buffer, int offset, int count)
            throws IOException {
        checkBounds(buffer, offset, count);
        ensureWritableRequest();
        int position = offset;
        int remaining = count;
        while (remaining > 0) {
            int capacity = session.getSendMax();
            int room = capacity - putBuffer.size();
            if (room <= 0) {
                flushPut(false);
                if (completed) {
                    throw new IOException("OBEX request has already ended");
                }
                continue;
            }
            int chunk = Math.min(remaining, room);
            putBuffer.write(buffer, position, chunk);
            position += chunk;
            remaining -= chunk;
            if (putBuffer.size() >= capacity) {
                flushPut(false);
                if (completed) {
                    throw new IOException("OBEX request has already ended");
                }
            }
        }
    }

    private void flushPutBuffer() throws IOException {
        ensureOpen();
        if (completed || (type == ClientSessionImpl.TYPE_GET && getFinalSent)) {
            return;
        }
        if (putBuffer.size() > 0) {
            flushPut(false);
        }
    }

    private void flushPut(boolean finalChunk) throws IOException {
        ensureOpen();
        if (completed) {
            return;
        }
        if (type == ClientSessionImpl.TYPE_GET) {
            /*
             * Headers queued by sendHeaders after openOutputStream belong
             * before the first body packet.
             */
            sendPendingGetHeaders();
            if (completed) {
                /*
                 * The peer rejected the request headers. Returning here would
                 * leave a full putBuffer and make a bulk write spin.
                 */
                throw new IOException("OBEX GET request was rejected before "
                        + "the body");
            }
        }
        byte[] data = putBuffer.toByteArray();
        putBuffer.reset();
        int offset = 0;
        while (true) {
            int room = bodyRoom();
            int remaining = data.length - offset;
            if (finalChunk && remaining <= room) {
                byte[] chunk = copy(data, offset, remaining);
                sendBodyPacket(true, chunk);
                return;
            }
            if (room <= 0) {
                throw new IOException("no room for an OBEX Body header");
            }
            int count = Math.min(remaining, room);
            byte[] chunk = copy(data, offset, count);
            sendBodyPacket(false, chunk);
            offset += count;
            if (completed) {
                throw new IOException("OBEX peer ended the request body");
            }
            if (offset >= data.length) {
                return;
            }
        }
    }

    private void sendBodyPacket(boolean finalPacket, byte[] chunk)
            throws IOException {
        boolean get = type == ClientSessionImpl.TYPE_GET;
        int code;
        if (get) {
            code = finalPacket ? ObexPacket.OP_GET_FINAL : ObexPacket.OP_GET;
        } else {
            code = finalPacket ? ObexPacket.OP_PUT_FINAL : ObexPacket.OP_PUT;
        }
        ObexPacket packet = ObexPacket.request(code, null, null);
        addOrdered(packet, new Vector());
        if (chunk != null) {
            packet.addRawHeader(finalPacket
                    ? ObexHeader.END_OF_BODY : ObexHeader.BODY, chunk);
        }
        try {
            ObexPacket response = sendWithAuth(packet);
            if (get) {
                processGetResponse(response);
                if (finalPacket) {
                    getFinalSent = true;
                }
            } else {
                processPutResponse(response, finalPacket);
            }
        } catch (ObexLocalException e) {
            throw e;
        } catch (ObexAuthException e) {
            closed = true;
            session.operationFinished(this);
            throw e;
        } catch (IOException e) {
            failTransport(e);
        }
        if (!finalPacket && completed) {
            throw new IOException("OBEX peer ended "
                    + (get ? "GET" : "PUT") + " with response 0x"
                    + Integer.toHexString(finalCode));
        }
    }

    private int bodyRoom() {
        int connectionLength = session.getConnectionID() >= 0L ? 5 : 0;
        return session.getSendMax() - (3 + connectionLength + 3);
    }

    private void finishRequest() throws IOException {
        if (completed) {
            return;
        }
        if (type == ClientSessionImpl.TYPE_GET) {
            if (getFinalSent) {
                return;
            }
            if (outputOpened) {
                sendPendingGetHeaders();
                if (completed) {
                    return;
                }
                flushPut(true);
            } else {
                sendGetFinal(pendingGetHeaders);
                pendingGetHeaders = null;
            }
            return;
        }
        if (!outputOpened) {
            sendBodyPacket(true, null);
            return;
        }
        if (closed || completed) {
            return;
        }
        flushPut(true);
    }

    private void sendPendingGetHeaders() throws IOException {
        if (getFinalSent) {
            pendingGetHeaders = null;
            return;
        }
        if (pendingGetHeaders == null || pendingGetHeaders.size() == 0) {
            pendingGetHeaders = null;
            return;
        }
        Vector encoded = pendingGetHeaders;
        pendingGetHeaders = null;
        Vector packets = split(encoded);
        for (int i = 0; i < packets.size(); i++) {
            ObexPacket packet = ObexPacket.request(ObexPacket.OP_GET, null,
                    null);
            addOrdered(packet, (Vector) packets.elementAt(i));
            try {
                ObexPacket response = sendWithAuth(packet);
                processGetResponse(response);
            } catch (ObexLocalException e) {
                throw e;
            } catch (ObexAuthException e) {
                throw e;
            } catch (IOException e) {
                failTransport(e);
            }
            if (completed) {
                return;
            }
        }
    }

    /**
     * Makes this operation and every stream already obtained from it terminal
     * after a transport failure. Local packet failures and authentication
     * failures are not transport failures and must leave the session reusable.
     */
    private void failTransport(IOException failure) throws IOException {
        if (failure instanceof AbortHandoffException) {
            throw failure;
        }
        if (!closed) {
            closed = true;
            session.operationFailed(this, failure);
        }
        throw failure;
    }

    private AbortHandoffException abortHandoffFailure() {
        if (streamClosePending) {
            return new AbortHandoffException(
                    "OBEX GET read interrupted by stream close");
        }
        return new AbortHandoffException();
    }

    private static final class AbortHandoffException
            extends InterruptedIOException {
        AbortHandoffException() {
            super("OBEX operation was aborted");
        }

        AbortHandoffException(String message) {
            super(message);
        }
    }

    /**
     * Makes this operation and every stream already obtained from it terminal
     * after an authentication failure. The transport itself is reusable, as
     * for other {@link ObexAuthException} paths.
     */
    private void failAuthentication() {
        /*
         * End only the challenge that failed. The session must still require
         * authentication for the next operation and must not gain access from
         * a later successful-looking response.
         */
        session.getAuth().failChallenge();
        if (!closed) {
            closed = true;
            session.operationFinished(this);
        }
    }

    private void ensureOpen() throws IOException {
        if (closed) {
            throw new IOException("OBEX operation is closed");
        }
    }

    private void ensureWritableRequest() throws IOException {
        ensureOpen();
        if (type == ClientSessionImpl.TYPE_GET) {
            /*
             * A terminal response to a non-final GET ends the request body.
             * Buffering more bytes would silently discard them.
             */
            if (getFinalSent || completed) {
                throw new IOException("OBEX GET request has already ended");
            }
        } else if (completed) {
            throw new IOException("OBEX PUT operation has already ended");
        }
    }

    private void ensureInputReadable() throws IOException {
        if (inputClosed) {
            throw new IOException("OBEX input stream is closed");
        }
    }

    private static boolean isSuccess(int code) {
        return code >= ResponseCodes.OBEX_HTTP_OK
                && code <= ResponseCodes.OBEX_HTTP_PARTIAL;
    }

    private static void checkBounds(byte[] buffer, int offset, int count) {
        if (offset < 0 || count < 0 || offset > buffer.length - count) {
            throw new IndexOutOfBoundsException();
        }
    }

    private static byte[] copy(byte[] source, int offset, int length) {
        byte[] out = new byte[length];
        System.arraycopy(source, offset, out, 0, length);
        return out;
    }

    private final class RequestBodyOutputStream extends OutputStream {
        public void write(int value) throws IOException {
            putWrite(value);
        }

        public void write(byte[] buffer, int offset, int length)
                throws IOException {
            putWrite(buffer, offset, length);
        }

        public void flush() throws IOException {
            flushPutBuffer();
        }

        public void close() throws IOException {
            if (closed || completed) {
                return;
            }
            if (type == ClientSessionImpl.TYPE_GET && getFinalSent) {
                return;
            }
            flushPut(true);
        }
    }

    private final class ResponseInputStream extends InputStream {
        public int read() throws IOException {
            return readResponseBody();
        }

        public int read(byte[] buffer, int offset, int length)
                throws IOException {
            return readResponseBody(buffer, offset, length);
        }

        public int available() throws IOException {
            ensureOpen();
            ensureInputReadable();
            int total = 0;
            for (int i = 0; i < bodyChunks.size(); i++) {
                byte[] chunk = (byte[]) bodyChunks.elementAt(i);
                total += chunk.length - (i == 0 ? bodyChunkOffset : 0);
            }
            return total;
        }

        public void close() throws IOException {
            if (inputClosed) {
                return;
            }
            inputClosed = true;
            if (completed) {
                /*
                 * A stream close after EOF does not end the Operation. Its
                 * response code and headers stay available until the
                 * application closes the Operation itself.
                 */
                return;
            }
            OperationImpl.this.close();
        }
    }
}
