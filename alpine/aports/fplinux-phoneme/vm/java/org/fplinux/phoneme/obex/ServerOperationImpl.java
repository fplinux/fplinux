package org.fplinux.phoneme.obex;

import javax.obex.*;

import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.Vector;

/**
 * Server-side PUT/GET operation for one accepted ServerSessionImpl.
 */
final class ServerOperationImpl implements Operation {

    private static final int RESPONSE_CONTINUE = 0x90;
    private static final int RESPONSE_OK = 0xA0;

    private final ServerSessionImpl session;
    private final boolean getOperation;
    private final HeaderSetImpl received;
    private final ByteArrayOutputStream outputBuffer;
    private final ByteArrayOutputStream headerBody;
    private final ByteArrayOutputStream withheldBody;

    private Vector responseHeaders;
    private Vector putHeaderQueue;
    private ObexPacket currentPacket;
    private byte[] body;
    private int bodyOffset;
    private boolean currentFinal;
    private boolean requestAcknowledged;
    private boolean aborted;
    private boolean finished;
    private boolean operationClosed;
    private boolean truncated;
    private boolean failed;

    private long length;
    private String objectType;
    private long totalBody;
    private boolean sawBodyOrEob;
    private boolean sawEob;
    private boolean putDelete;
    private boolean putEmpty;

    /*
     * One request/input stream and one response/output stream per Operation.
     * Closing one direction must not close the other, and a raw or data
     * accessor owns its direction even after close.
     */
    private InputStream inputStream;
    private boolean inputOpened;
    private boolean inputClosed;
    private OutputStream outputStream;
    private boolean outputOpened;
    private boolean outputClosed;

    ServerOperationImpl(ServerSessionImpl session, ObexPacket first,
            boolean getOperation) throws IOException {
        this.session = session;
        this.getOperation = getOperation;
        this.received = new HeaderSetImpl(HeaderSetImpl.MODE_SERVER,
                session.getHeaderSetLifetime());
        this.received.importPacket(first);
        this.outputBuffer = new ByteArrayOutputStream();
        this.headerBody = new ByteArrayOutputStream();
        this.withheldBody = new ByteArrayOutputStream();
        this.length = -1L;
        this.body = new byte[0];
        this.currentPacket = first;
        this.currentFinal = isFinalRequest(first);
        readMetadata(first);
        readBody(first);
    }

    ServerOperationImpl(ServerSessionImpl session, ObexPacket first,
            boolean getOperation, HeaderSetImpl request) throws IOException {
        this(session, first, getOperation);
        if (request != null) {
            int[] ids = request.getHeaderList();
            if (ids != null) {
                for (int i = 0; i < ids.length; i++) {
                    received.setHeader(ids[i], request.getHeader(ids[i]));
                }
            }
            Object lengthValue = request.getHeader(HeaderSet.LENGTH);
            if (lengthValue != null) {
                length = ((Long) lengthValue).longValue();
            }
            Object typeValue = request.getHeader(HeaderSet.TYPE);
            if (typeValue != null) {
                objectType = (String) typeValue;
            }
        }
    }

    private void readMetadata(ObexPacket packet) throws IOException {
        ObexHeader lengthHeader = packet.getHeader(HeaderSet.LENGTH);
        if (lengthHeader != null) {
            Object value = HeaderCodec.decodeValue(HeaderSet.LENGTH,
                    lengthHeader.getValue());
            length = ((Long) value).longValue();
        }
        ObexHeader typeHeader = packet.getHeader(HeaderSet.TYPE);
        if (typeHeader != null) {
            objectType = (String) HeaderCodec.decodeValue(HeaderSet.TYPE,
                    typeHeader.getValue());
        }
    }

    private void readBody(ObexPacket packet) {
        body = extractBody(packet);
        bodyOffset = 0;
        totalBody += body.length;
        sawBodyOrEob = sawBodyOrEob || packet.getHeader(ObexHeader.BODY) != null
                || packet.getHeader(ObexHeader.END_OF_BODY) != null;
        sawEob = sawEob || packet.getHeader(ObexHeader.END_OF_BODY) != null;
        currentFinal = isFinalRequest(packet);
        if (currentFinal && !getOperation) {
            putDelete = !sawBodyOrEob;
            putEmpty = sawEob && totalBody == 0L;
        }
    }

    private byte[] extractBody(ObexPacket packet) {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        Vector headers = packet.getHeaders();
        for (int i = 0; i < headers.size(); i++) {
            ObexHeader header = (ObexHeader) headers.elementAt(i);
            if (header.getId() == ObexHeader.BODY
                    || header.getId() == ObexHeader.END_OF_BODY) {
                byte[] value = header.getValue();
                out.write(value, 0, value.length);
            }
        }
        return out.toByteArray();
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
        return openRequestInput(false);
    }

    public DataInputStream openDataInputStream() throws IOException {
        return (DataInputStream) openRequestInput(true);
    }

    public OutputStream openOutputStream() throws IOException {
        return openResponseOutput(false);
    }

    public DataOutputStream openDataOutputStream() throws IOException {
        return (DataOutputStream) openResponseOutput(true);
    }

    private InputStream openRequestInput(boolean data) throws IOException {
        ensureOpen();
        if (inputOpened) {
            throw new IOException("OBEX input stream is already open");
        }
        inputOpened = true;
        if (inputStream == null) {
            inputStream = new RequestBodyInputStream();
        }
        if (data) {
            return new DataInputStream(inputStream);
        }
        return inputStream;
    }

    private OutputStream openResponseOutput(boolean data) throws IOException {
        ensureOpen();
        if (outputOpened) {
            throw new IOException("OBEX output stream is already open");
        }
        outputOpened = true;
        outputStream = newOutputStream();
        if (data) {
            if (getOperation) {
                /*
                 * DataOutputStream.close() flushes first. A server GET body
                 * written before an error return code must not become a
                 * CONTINUE; an explicit flush still delivers it.
                 */
                return new GetDataOutputStream((GetOutputStream) outputStream);
            }
            return new DataOutputStream(outputStream);
        }
        return outputStream;
    }

    private OutputStream newOutputStream() {
        if (getOperation) {
            return new GetOutputStream();
        }
        return new PutResponseOutputStream();
    }

    public int getResponseCode() throws IOException {
        throw new IOException("response code is not available on an OBEX "
                + "server operation");
    }

    public HeaderSet getReceivedHeaders() throws IOException {
        ensureOpen();
        HeaderSetImpl snapshot = new HeaderSetImpl(HeaderSetImpl.MODE_SERVER,
                session.getHeaderSetLifetime());
        int[] ids = received.getHeaderList();
        if (ids != null) {
            for (int i = 0; i < ids.length; i++) {
                snapshot.setHeader(ids[i], received.getHeader(ids[i]));
            }
        }
        return snapshot;
    }

    public void sendHeaders(HeaderSet headers) throws IOException {
        ensureOpen();
        if (headers == null) {
            throw new NullPointerException("headers");
        }
        if (!(headers instanceof HeaderSetImpl)
                || !((HeaderSetImpl) headers).isApplicationCreated()) {
            throw new IllegalArgumentException("HeaderSet was not created by "
                    + "a server handler");
        }
        Vector encoded = session.encodeHeaders((HeaderSetImpl) headers);
        if (getOperation) {
            sendGetHeaders(encoded);
            return;
        }
        sendPutHeaders(encoded);
    }

    private void sendPutHeaders(Vector encoded) throws IOException {
        if (encoded == null || encoded.size() == 0) {
            return;
        }
        if (putHeaderQueue == null) {
            putHeaderQueue = new Vector();
        }
        appendHeaders(putHeaderQueue, encoded);
        if (session.hasPendingAuthChallenge()) {
            withholdBufferedBody();
        }
        if (currentFinal) {
            /*
             * A final request cannot be acknowledged with CONTINUE. Headers
             * queued after a short final body belong to the final response.
             */
            pumpPutHeaders();
            mergeHeaderBody();
            return;
        }
        if (requestAcknowledged) {
            return;
        }
        if (bodyOffset < body.length) {
            if (putHeaderQueue.size() > 0
                    && 3 + encodedLength(putHeaderQueue)
                    <= session.getSendMax()
                    - session.pendingReplyAuthLength()) {
                Vector group = takePutHeaderGroup();
                session.sendEncodedContinue(group);
                requestAcknowledged = true;
            }
            return;
        }
        pumpPutHeaders();
        mergeHeaderBody();
    }

    private void pumpPutHeaders() throws IOException {
        while (putHeaderQueue != null && putHeaderQueue.size() > 0) {
            if (currentFinal) {
                movePutHeadersToFinal();
                return;
            }
            Vector group = takePutHeaderGroup();
            session.sendEncodedContinue(group);
            requestAcknowledged = true;
            if (putHeaderQueue.size() == 0) {
                return;
            }
            readPutHeaderContinuation();
            if (aborted || failed) {
                return;
            }
        }
    }

    private Vector takePutHeaderGroup() throws IOException {
        Vector groups;
        try {
            groups = ObexClientPackets.split(putHeaderQueue,
                    session.getSendMax()
                    - session.pendingReplyAuthLength(), -1L, false);
        } catch (IOException e) {
            overflowHeaders();
            throw e;
        }
        Vector group = (Vector) groups.elementAt(0);
        for (int i = 0; i < group.size(); i++) {
            putHeaderQueue.removeElement(group.elementAt(i));
        }
        return group;
    }

    private void movePutHeadersToFinal() throws IOException {
        if (putHeaderQueue == null || putHeaderQueue.size() == 0) {
            return;
        }
        queueResponseHeaders(putHeaderQueue);
        putHeaderQueue.removeAllElements();
        if (responseHeaders != null
                && 3 + encodedLength(responseHeaders)
                > session.getSendMax()) {
            overflowHeaders();
        }
    }

    private void queueResponseHeaders(Vector encoded) {
        if (responseHeaders == null) {
            responseHeaders = new Vector();
        }
        appendHeaders(responseHeaders, encoded);
    }

    private static void appendHeaders(Vector target, Vector source) {
        if (source == null) {
            return;
        }
        for (int i = 0; i < source.size(); i++) {
            target.addElement(source.elementAt(i));
        }
    }

    private void mergeHeaderBody() {
        if (headerBody.size() == 0) {
            return;
        }
        body = headerBody.toByteArray();
        bodyOffset = 0;
        headerBody.reset();
    }

    private void withholdBufferedBody() {
        if (bodyOffset < body.length) {
            withheldBody.write(body, bodyOffset, body.length - bodyOffset);
        }
        if (headerBody.size() > 0) {
            byte[] extra = headerBody.toByteArray();
            withheldBody.write(extra, 0, extra.length);
            headerBody.reset();
        }
        bodyOffset = body.length;
    }

    private void restoreWithheldBeforeHeaderBody() {
        if (withheldBody.size() == 0) {
            return;
        }
        byte[] preserved = withheldBody.toByteArray();
        headerBody.reset();
        headerBody.write(preserved, 0, preserved.length);
        withheldBody.reset();
    }

    private void prependWithheldToBody() {
        if (withheldBody.size() == 0) {
            return;
        }
        byte[] preserved = withheldBody.toByteArray();
        byte[] combined = new byte[preserved.length + body.length];
        System.arraycopy(preserved, 0, combined, 0, preserved.length);
        System.arraycopy(body, 0, combined, preserved.length, body.length);
        body = combined;
        bodyOffset = 0;
        withheldBody.reset();
    }

    private void appendHeaderBodyToBody() {
        if (headerBody.size() == 0) {
            return;
        }
        byte[] extra = headerBody.toByteArray();
        byte[] combined = new byte[body.length + extra.length];
        System.arraycopy(body, 0, combined, 0, body.length);
        System.arraycopy(extra, 0, combined, body.length, extra.length);
        body = combined;
        bodyOffset = 0;
        headerBody.reset();
    }

    private void appendBody(ObexPacket packet) {
        byte[] chunk = extractBody(packet);
        headerBody.write(chunk, 0, chunk.length);
        totalBody += chunk.length;
        sawBodyOrEob = sawBodyOrEob
                || packet.getHeader(ObexHeader.BODY) != null
                || packet.getHeader(ObexHeader.END_OF_BODY) != null;
        sawEob = sawEob || packet.getHeader(ObexHeader.END_OF_BODY) != null;
        currentFinal = isFinalRequest(packet);
        if (currentFinal && !getOperation) {
            putDelete = !sawBodyOrEob;
            putEmpty = sawEob && totalBody == 0L;
        }
    }

    private void overflowHeaders() throws IOException {
        session.sendEncodedResponse(ResponseCodes.OBEX_HTTP_REQ_TOO_LARGE,
                new Vector());
        failed = true;
        finished = true;
        throw new IOException("typed headers exceed the peer packet size");
    }

    private void readPutHeaderContinuation() throws IOException {
        ObexPacket packet;
        try {
            packet = session.readRequest();
        } catch (IOException e) {
            truncated = true;
            throw e;
        }
        if (!session.validateConnectionId(packet)) {
            aborted = true;
            throw new IOException("OBEX Connection ID mismatch");
        }
        int code = packet.getCode();
        if (code == ObexPacket.OP_ABORT) {
            if (!session.handleAuthPacket(packet)) {
                aborted = true;
                throw new IOException("OBEX ABORT authentication failed");
            }
            session.sendResponse(RESPONSE_OK, null);
            aborted = true;
            throw new IOException("OBEX PUT aborted by the client");
        }
        if (code != ObexPacket.OP_PUT
                && code != ObexPacket.OP_PUT_FINAL) {
            session.sendResponse(ResponseCodes.OBEX_HTTP_BAD_REQUEST, null);
            aborted = true;
            throw new IOException("invalid OBEX PUT continuation");
        }
        try {
            if (!session.handleAuthPacket(packet)) {
                aborted = true;
                throw new IOException("OBEX authentication failed");
            }
            if (!getOperation && session.isReadOnly()) {
                session.sendResponse(ResponseCodes.OBEX_HTTP_FORBIDDEN, null);
                aborted = true;
                throw new IOException("OBEX read-only authentication rejects "
                        + "PUT body");
            }
            if (!getOperation) {
                restoreWithheldBeforeHeaderBody();
            }
            received.importPacket(packet);
            readMetadata(packet);
            appendBody(packet);
        } catch (IOException e) {
            if (!aborted) {
                session.sendResponse(ResponseCodes.OBEX_HTTP_BAD_REQUEST,
                        null);
                failed = true;
                finished = true;
            }
            throw e;
        }
        currentPacket = packet;
        requestAcknowledged = false;
    }

    private void sendGetHeaders(Vector encoded) throws IOException {
        if (encoded == null || encoded.size() == 0) {
            return;
        }
        if (!currentFinal) {
            /*
             * The request body is still streaming. Answering with a response
             * CONTINUE would consume a request packet as if it were a
             * response continuation. Keep the headers for the request phase
             * and send them with the next request acknowledgement or the
             * final response.
             */
            queueResponseHeaders(encoded);
            return;
        }
        Vector packets;
        try {
            packets = ObexClientPackets.split(encoded,
                    session.getSendMax()
                    - session.pendingReplyAuthLength(), -1L, false);
        } catch (IOException e) {
            session.sendEncodedResponse(ResponseCodes.OBEX_HTTP_REQ_TOO_LARGE,
                    new Vector());
            failed = true;
            finished = true;
            throw e;
        }
        for (int i = 0; i < packets.size(); i++) {
            session.sendEncodedContinue((Vector) packets.elementAt(i));
            readContinuation();
            if (aborted || failed) {
                return;
            }
        }
    }

    public void abort() throws IOException {
        throw new IOException("a server application must not call abort()");
    }

    public void close() throws IOException {
        operationClosed = true;
    }

    boolean isAborted() {
        return aborted;
    }

    boolean isPutDelete() {
        return putDelete;
    }

    boolean isCreateEmpty() {
        return putEmpty;
    }

    boolean isTruncated() {
        return truncated;
    }

    boolean isFailed() {
        return failed;
    }

    boolean isFinalRequest() {
        return currentFinal;
    }

    void drainToFinal() throws IOException {
        while (!currentFinal) {
            fetchNextRequest();
            if (aborted) {
                throw new IOException("OBEX request was aborted");
            }
        }
    }

    void finishPut(int code) throws IOException {
        if (aborted || finished) {
            return;
        }
        movePutHeadersToFinal();
        Vector headers = responseHeaders;
        responseHeaders = null;
        byte[] responseBody = outputBuffer.toByteArray();
        outputBuffer.reset();
        int bodyId = responseBody.length > 0 ? ObexHeader.END_OF_BODY : 0;
        int bodyLength = responseBody.length > 0 ? 3 + responseBody.length : 0;
        if (headers != null
                && 3 + encodedLength(headers) + bodyLength
                + session.pendingReplyAuthLength() > session.getSendMax()) {
            session.sendEncodedResponse(ResponseCodes.OBEX_HTTP_REQ_TOO_LARGE,
                    new Vector());
            failed = true;
            finished = true;
            return;
        }
        session.sendEncodedResponse(code, headers, bodyId, responseBody);
        finished = true;
    }

    void finishGet(int code) throws IOException {
        if (aborted || finished) {
            return;
        }
        if (!currentFinal) {
            drainToFinal();
            if (aborted || failed || finished) {
                return;
            }
        }
        if (code != RESPONSE_OK) {
            Vector headers = responseHeaders;
            responseHeaders = null;
            if (headers != null
                    && 3 + encodedLength(headers)
                    + session.pendingReplyAuthLength()
                    > session.getSendMax()) {
                session.sendEncodedResponse(ResponseCodes.OBEX_HTTP_REQ_TOO_LARGE,
                        new Vector());
                failed = true;
            } else {
                session.sendEncodedResponse(code, headers);
            }
            finished = true;
            return;
        }
        if (responseHeaders != null) {
            Vector headers = responseHeaders;
            responseHeaders = null;
            sendGetHeaders(headers);
            if (aborted || failed) {
                return;
            }
        }
        while (true) {
            int room = bodyRoom();
            if (outputBuffer.size() == 0 && room >= 0) {
                break;
            }
            if (room <= 0 || outputBuffer.size() > room) {
                sendContinue();
                if (aborted) {
                    return;
                }
                continue;
            }
            break;
        }
        byte[] remaining = outputBuffer.toByteArray();
        outputBuffer.reset();
        session.sendEncodedResponse(RESPONSE_OK, null, ObexHeader.END_OF_BODY,
                remaining);
        finished = true;
    }

    private void sendContinue() throws IOException {
        int room = bodyRoom();
        if (room <= 0) {
            throw new IOException("no room for an OBEX Body header");
        }
        byte[] all = outputBuffer.toByteArray();
        int count = Math.min(all.length, room);
        byte[] chunk = new byte[count];
        System.arraycopy(all, 0, chunk, 0, count);
        outputBuffer.reset();
        if (count < all.length) {
            outputBuffer.write(all, count, all.length - count);
        }
        sendChunk(chunk);
    }

    private void sendChunk(byte[] chunk) throws IOException {
        Vector headers = responseHeaders;
        responseHeaders = null;
        session.sendEncodedResponse(RESPONSE_CONTINUE, headers,
                ObexHeader.BODY, chunk);
        if (currentFinal) {
            readContinuation();
        } else {
            /*
             * The request body is still streaming. The response CONTINUE is
             * also the acknowledgement for the next request packet, so read
             * it as a request and discard its body instead of storing the
             * whole request before the handler returns.
             */
            readRequestContinuation();
        }
    }

    /**
     * Advances a GET request phase from the response path. The request body
     * is drained, not accumulated: the handler is already streaming the
     * response and has not read the input.
     */
    private void readRequestContinuation() throws IOException {
        ObexPacket packet;
        try {
            packet = session.readRequest();
        } catch (IOException e) {
            truncated = true;
            throw e;
        }
        if (!session.validateConnectionId(packet)) {
            aborted = true;
            throw new IOException("OBEX Connection ID mismatch");
        }
        int code = packet.getCode();
        if (code == ObexPacket.OP_ABORT) {
            if (!session.handleAuthPacket(packet)) {
                aborted = true;
                throw new IOException("OBEX ABORT authentication failed");
            }
            session.sendResponse(RESPONSE_OK, null);
            aborted = true;
            throw new IOException("OBEX GET aborted by the client");
        }
        if (!isRequestPacket(code)) {
            session.sendResponse(ResponseCodes.OBEX_HTTP_BAD_REQUEST, null);
            aborted = true;
            throw new IOException("invalid OBEX GET continuation");
        }
        try {
            if (!session.handleAuthPacket(packet)) {
                aborted = true;
                throw new IOException("OBEX authentication failed");
            }
            received.importPacket(packet);
            readMetadata(packet);
            currentFinal = isFinalRequest(packet);
            body = new byte[0];
            bodyOffset = 0;
        } catch (IOException e) {
            if (!aborted) {
                session.sendResponse(ResponseCodes.OBEX_HTTP_BAD_REQUEST,
                        null);
                failed = true;
                finished = true;
            }
            throw e;
        }
        currentPacket = packet;
        requestAcknowledged = false;
    }

    private void readContinuation() throws IOException {
        ObexPacket packet;
        try {
            packet = session.readRequest();
        } catch (IOException e) {
            truncated = true;
            throw e;
        }
        if (!session.validateConnectionId(packet)) {
            aborted = true;
            throw new IOException("OBEX Connection ID mismatch");
        }
        int code = packet.getCode();
        if (code == ObexPacket.OP_ABORT) {
            if (!session.handleAuthPacket(packet)) {
                aborted = true;
                throw new IOException("OBEX ABORT authentication failed");
            }
            session.sendResponse(RESPONSE_OK, null);
            aborted = true;
            throw new IOException("OBEX GET aborted by the client");
        }
        if (code != ObexPacket.OP_GET_FINAL || hasBody(packet)) {
            /*
             * After the request is final, a GET_FINAL asks for the next
             * response chunk. Request body belongs to the request phase and
             * must not be consumed here.
             */
            session.sendResponse(ResponseCodes.OBEX_HTTP_BAD_REQUEST, null);
            aborted = true;
            throw new IOException("invalid OBEX GET continuation");
        }
        try {
            if (!session.handleAuthPacket(packet)) {
                aborted = true;
                throw new IOException("OBEX authentication failed");
            }
            received.importPacket(packet);
            readMetadata(packet);
        } catch (IOException e) {
            if (!aborted) {
                session.sendResponse(ResponseCodes.OBEX_HTTP_BAD_REQUEST,
                        null);
                failed = true;
                finished = true;
            }
            throw e;
        }
    }

    private void fetchNextRequest() throws IOException {
        if (!requestAcknowledged) {
            if (responseHeaders != null
                    && 3 + encodedLength(responseHeaders)
                    > session.getSendMax()) {
                overflowHeaders();
            }
            try {
                session.sendEncodedContinue(responseHeaders);
            } catch (IOException e) {
                failed = true;
                throw e;
            }
            responseHeaders = null;
            requestAcknowledged = true;
        }
        ObexPacket packet;
        try {
            packet = session.readRequest();
        } catch (IOException e) {
            truncated = true;
            throw e;
        }
        if (!session.validateConnectionId(packet)) {
            aborted = true;
            throw new IOException("OBEX Connection ID mismatch");
        }
        requestAcknowledged = false;
        int code = packet.getCode();
        if (code == ObexPacket.OP_ABORT) {
            if (!session.handleAuthPacket(packet)) {
                aborted = true;
                throw new IOException("OBEX ABORT authentication failed");
            }
            session.sendResponse(RESPONSE_OK, null);
            aborted = true;
            throw new IOException("OBEX " + (getOperation ? "GET" : "PUT")
                    + " aborted by the client");
        }
        if (!isRequestPacket(code)) {
            session.sendResponse(ResponseCodes.OBEX_HTTP_BAD_REQUEST, null);
            aborted = true;
            throw new IOException("invalid OBEX "
                    + (getOperation ? "GET" : "PUT") + " packet");
        }
        try {
            if (!session.handleAuthPacket(packet)) {
                aborted = true;
                throw new IOException("OBEX authentication failed");
            }
            if (!getOperation && session.isReadOnly()) {
                session.sendResponse(ResponseCodes.OBEX_HTTP_FORBIDDEN, null);
                aborted = true;
                throw new IOException("OBEX read-only authentication rejects "
                        + "PUT body");
            }
            received.importPacket(packet);
            readMetadata(packet);
            readBody(packet);
            prependWithheldToBody();
        } catch (IOException e) {
            if (!aborted) {
                session.sendResponse(ResponseCodes.OBEX_HTTP_BAD_REQUEST,
                        null);
                failed = true;
                finished = true;
            }
            throw e;
        }
        requestAcknowledged = false;
        currentPacket = packet;
        pumpPutHeaders();
        appendHeaderBodyToBody();
    }

    private boolean isRequestPacket(int code) {
        if (getOperation) {
            return code == ObexPacket.OP_GET
                    || code == ObexPacket.OP_GET_FINAL;
        }
        return code == ObexPacket.OP_PUT
                || code == ObexPacket.OP_PUT_FINAL;
    }

    private boolean isFinalRequest(ObexPacket packet) {
        return packet.getCode() == (getOperation
                ? ObexPacket.OP_GET_FINAL : ObexPacket.OP_PUT_FINAL);
    }

    private static boolean hasBody(ObexPacket packet) {
        return packet.getHeader(ObexHeader.BODY) != null
                || packet.getHeader(ObexHeader.END_OF_BODY) != null;
    }

    private void ensureOpen() throws IOException {
        if (aborted) {
            throw new IOException("OBEX operation was aborted");
        }
        if (finished) {
            throw new IOException("OBEX operation has already ended");
        }
        if (operationClosed) {
            throw new IOException("OBEX operation is closed");
        }
    }

    private void ensureInputReadable() throws IOException {
        ensureOpen();
        if (inputClosed) {
            throw new IOException("OBEX input stream is closed");
        }
    }

    private void ensureOutputWritable() throws IOException {
        ensureOpen();
        if (outputClosed) {
            throw new IOException("OBEX output stream is closed");
        }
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

    private int bodyRoom() throws IOException {
        int headerLength = 0;
        if (responseHeaders != null) {
            headerLength = encodedLength(responseHeaders);
        }
        return session.getSendMax() - (3 + headerLength + 3
                + session.pendingReplyAuthLength());
    }

    private int encodedLength(Vector headers) throws IOException {
        return ObexClientPackets.encodedLength(headers);
    }

    private final class RequestBodyInputStream extends InputStream {
        public int read() throws IOException {
            ensureInputReadable();
            while (bodyOffset >= body.length) {
                if (currentFinal) {
                    return -1;
                }
                fetchNextRequest();
                if (aborted) {
                    throw new IOException("OBEX operation aborted");
                }
            }
            return body[bodyOffset++] & 0xFF;
        }

        public int read(byte[] buffer, int offset, int count)
                throws IOException {
            checkBounds(buffer, offset, count);
            if (count == 0) {
                return 0;
            }
            int first = read();
            if (first < 0) {
                return -1;
            }
            buffer[offset] = (byte) first;
            int total = 1;
            while (total < count) {
                int next = read();
                if (next < 0) {
                    break;
                }
                buffer[offset + total] = (byte) next;
                total++;
            }
            return total;
        }

        public int available() throws IOException {
            ensureInputReadable();
            return body.length - bodyOffset;
        }

        public void close() throws IOException {
            inputClosed = true;
        }
    }

    private final class PutResponseOutputStream extends OutputStream {
        public void write(int value) throws IOException {
            ensureOutputWritable();
            checkResponseRoom(1);
            outputBuffer.write(value);
        }

        public void write(byte[] buffer, int offset, int count)
                throws IOException {
            ensureOutputWritable();
            checkResponseRoom(count);
            outputBuffer.write(buffer, offset, count);
        }

        public void flush() throws IOException {
            ensureOutputWritable();
        }

        public void close() throws IOException {
            /* The handler return code sends the buffered final body. */
            outputClosed = true;
        }
    }

    private void checkResponseRoom(int count) throws IOException {
        if (outputBuffer.size() + count > maxPutResponseBody()) {
            throw new IOException("OBEX PUT response body exceeds the "
                    + "peer packet size");
        }
    }

    private int maxPutResponseBody() throws IOException {
        int headerLength = responseHeaders == null
                ? 0 : encodedLength(responseHeaders);
        int room = session.getSendMax() - (3 + headerLength + 3
                + session.pendingReplyAuthLength());
        return room < 0 ? 0 : room;
    }

    private final class GetOutputStream extends OutputStream {
        public void write(int value) throws IOException {
            ensureOutputWritable();
            outputBuffer.write(value);
            flushChunks();
        }

        public void write(byte[] buffer, int offset, int count)
                throws IOException {
            checkBounds(buffer, offset, count);
            if (count == 0) {
                return;
            }
            ensureOutputWritable();
            int position = offset;
            int remaining = count;
            while (remaining > 0) {
                int room = bodyRoom();
                if (room <= 0) {
                    if (outputBuffer.size() > 0 || responseHeaders != null) {
                        sendContinue();
                        if (aborted) {
                            throw new IOException(
                                    "OBEX GET operation aborted");
                        }
                        continue;
                    }
                    throw new IOException("no room for an OBEX Body header");
                }
                if (outputBuffer.size() >= room) {
                    sendContinue();
                    if (aborted) {
                        throw new IOException("OBEX GET operation aborted");
                    }
                    continue;
                }
                if (outputBuffer.size() == 0 && remaining >= room) {
                    /*
                     * Send the packet-sized piece directly from the caller's
                     * array. The whole response is never copied into one
                     * buffer and sent again on each iteration.
                     */
                    sendChunk(copy(buffer, position, room));
                    if (aborted) {
                        throw new IOException("OBEX GET operation aborted");
                    }
                    position += room;
                    remaining -= room;
                    continue;
                }
                int chunk = Math.min(remaining, room - outputBuffer.size());
                outputBuffer.write(buffer, position, chunk);
                position += chunk;
                remaining -= chunk;
                if (outputBuffer.size() >= room) {
                    sendContinue();
                    if (aborted) {
                        throw new IOException("OBEX GET operation aborted");
                    }
                }
            }
        }

        public void flush() throws IOException {
            ensureOutputWritable();
            /*
             * An explicit flush moves the operation into the response phase
             * even before GET_FINAL. sendContinue() reads the next request
             * packet as a request and drains its body.
             */
            while (outputBuffer.size() > 0) {
                sendContinue();
                if (aborted) {
                    throw new IOException("OBEX GET operation aborted");
                }
            }
        }

        public void close() throws IOException {
            outputClosed = true;
        }
    }

    private final class GetDataOutputStream extends DataOutputStream {
        private final GetOutputStream output;

        GetDataOutputStream(GetOutputStream output) {
            super(output);
            this.output = output;
        }

        public void close() throws IOException {
            /*
             * Do not let the implicit DataOutputStream flush turn a short
             * body written for an error return code into a CONTINUE. An
             * explicit flush() still delivers the body.
             */
            output.close();
        }
    }

    private void flushChunks() throws IOException {
        while (true) {
            int room = bodyRoom();
            if (room > 0 && outputBuffer.size() >= room) {
                /*
                 * At a packet boundary the response phase starts even when
                 * the request body is not final. sendContinue() drains the
                 * next request packet without accumulating it, so a large
                 * response does not wait for the handler to read the input.
                 */
                sendContinue();
                if (aborted) {
                    throw new IOException("OBEX GET operation aborted");
                }
                continue;
            }
            if (room <= 0 && responseHeaders != null) {
                sendContinue();
                if (aborted) {
                    throw new IOException("OBEX GET operation aborted");
                }
                continue;
            }
            return;
        }
    }
}
