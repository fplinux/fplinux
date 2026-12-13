// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import javax.microedition.io.StreamConnection;
import javax.obex.HeaderSet;
import javax.obex.Operation;
import javax.obex.ResponseCodes;
import javax.obex.ServerRequestHandler;

/**
 * One input and one output stream per Operation for both directions.
 *
 * <p>The normal directions carry a PUT request body and a GET response body;
 * the reverse directions carry a GET request body and a PUT response body.
 * Raw and data accessors share one direction, so a second open fails before
 * and after close. Closing one direction leaves the other and the Operation
 * usable. Server response writes before the GET request reaches GET_FINAL are
 * buffered until the request phase ends, and pending client GET headers are
 * sent with the first request body packet.</p>
 */
public final class OperationStreamsTest {

    private static final byte[] GET_BODY = { 11, 22, 33, 44 };
    private static final byte[] PUT_BODY = { 1, 2, 3, 4, 5 };
    private static final byte[] RESPONSE_BODY = { 0x70, 0x71, 0x72, 0x73 };
    private static final byte[] LARGE_PUT_BODY = TestWire.payload(600, 0x10);
    private static final byte[] GET_REQUEST_BODY = TestWire.payload(700, 0x30);
    private static final byte[] EARLY_BODY = TestWire.payload(32, 0x50);
    private static final byte[] LARGE_BODY = TestWire.payload(1200, 0x70);
    private static final byte[] FLUSH_BODY = TestWire.payload(48, 0x51);

    private static int checks;
    private static int failures;

    private OperationStreamsTest() {
    }

    public static int runAll() {
        checks = 0;
        failures = 0;
        run("get-raw", new Scenario() {
            public void run() throws Exception { clientGetInputLifecycle(false); }
        });
        run("get-data", new Scenario() {
            public void run() throws Exception { clientGetInputLifecycle(true); }
        });
        run("put-raw", new Scenario() {
            public void run() throws Exception { clientPutOutputLifecycle(false); }
        });
        run("put-data", new Scenario() {
            public void run() throws Exception { clientPutOutputLifecycle(true); }
        });
        run("put-input-raw", new Scenario() {
            public void run() throws Exception { serverPutInputClose(false); }
        });
        run("put-input-data", new Scenario() {
            public void run() throws Exception { serverPutInputClose(true); }
        });
        run("put-final", new Scenario() {
            public void run() throws Exception { serverPutFinalHeaders(); }
        });
        run("put-index", new Scenario() {
            public void run() throws Exception { serverPutInputIndex(); }
        });
        run("get-output-raw", new Scenario() {
            public void run() throws Exception { serverGetOutputOnce(false); }
        });
        run("get-output-data", new Scenario() {
            public void run() throws Exception { serverGetOutputOnce(true); }
        });
        run("request-body-raw", new Scenario() {
            public void run() throws Exception { clientGetRequestBody(false); }
        });
        run("request-body-data", new Scenario() {
            public void run() throws Exception { clientGetRequestBody(true); }
        });
        run("early-response", new Scenario() {
            public void run() throws Exception { serverGetEarlyResponse(); }
        });
        run("early-flush", new Scenario() {
            public void run() throws Exception { serverGetEarlyFlushDrain(); }
        });
        run("large-response", new Scenario() {
            public void run() throws Exception { serverGetLargeResponse(false); }
        });
        run("large-drain", new Scenario() {
            public void run() throws Exception { serverGetLargeResponse(true); }
        });
        run("large-early-stream", new Scenario() {
            public void run() throws Exception { serverGetLargeEarlyStream(); }
        });
        run("put-response", new Scenario() {
            public void run() throws Exception { clientPutResponseBody(); }
        });
        run("put-continue-body", new Scenario() {
            public void run() throws Exception { clientPutSkipsContinueBody(); }
        });
        run("get-terminal", new Scenario() {
            public void run() throws Exception { clientGetTerminalEndsWrites(); }
        });
        run("get-header-refusal", new Scenario() {
            public void run() throws Exception { clientGetHeaderRefusal(); }
        });
        run("get-input-close", new Scenario() {
            public void run() throws Exception { serverGetRequestClose(); }
        });
        run("put-output-close", new Scenario() {
            public void run() throws Exception { serverPutOutputClosedWrite(); }
        });
        run("forms", new Scenario() {
            public void run() throws Exception { preservedForms(); }
        });
        run("abort", new Scenario() {
            public void run() throws Exception { abortPreserved(); }
        });
        System.out.println("OBEX-OPERATION-STREAMS pass=" + (checks - failures)
                + " fail=" + failures);
        return failures;
    }

    public static void main(String[] args) {
        if (runAll() != 0) {
            System.exit(1);
        }
    }

    private interface Scenario {
        void run() throws Exception;
    }

    private static void run(String name, Scenario scenario) {
        try {
            scenario.run();
        } catch (Throwable failure) {
            failures++;
            System.out.println("FAIL " + name + " uncaught " + failure);
            failure.printStackTrace();
        }
    }

    private static void clientGetInputLifecycle(boolean dataFirst)
            throws Exception {
        String prefix = dataFirst ? "get.data" : "get.raw";
        StreamConnection[] pair = Loopback.pair();
        Handler handler = new Handler(Handler.GET_REPLY);
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 255,
                new ObexAuthTestPrimitive());
        ServerSessionImpl server = new ServerSessionImpl(pair[1], 255,
                handler, null, 7L, new ObexAuthTestPrimitive());
        server.start();
        try {
            check(prefix + ".connect", client.connect(null).getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "connect failed");
            HeaderSet request = client.createHeaderSet();
            request.setHeader(HeaderSet.NAME, "get-life");
            Operation operation = client.get(request);
            InputStream input = dataFirst
                    ? operation.openDataInputStream()
                    : operation.openInputStream();

            check(prefix + ".raw-reopen-before", openInputFails(operation),
                    "raw input reopened before close");
            check(prefix + ".data-reopen-before", openDataInputFails(operation),
                    "data input reopened before close");

            byte[] first = new byte[1];
            check(prefix + ".first", input.read(first, 0, 1) == 1
                    && (first[0] & 0xFF) == (GET_BODY[0] & 0xFF),
                    "first byte differs");

            expectReadIoobe(prefix + ".index.negative", input,
                    new byte[8], -1, 1);
            expectReadIoobe(prefix + ".index.overrun", input,
                    new byte[2], 1, 2);
            expectReadIoobe(prefix + ".index.length-negative", input,
                    new byte[8], 0, -1);
            expectReadIoobe(prefix + ".index.zero-past-end", input,
                    new byte[8], 9, 0);
            check(prefix + ".index.zero-at-end",
                    input.read(new byte[8], 8, 0) == 0,
                    "zero-length read at the end must return 0");

            byte[] rest = new byte[GET_BODY.length - 1];
            int count = readFully(input, rest);
            check(prefix + ".rest", count == rest.length
                    && TestWire.same(rest, slice(GET_BODY, 1)),
                    "count=" + count);
            check(prefix + ".eof", input.read() == -1, "body did not end");

            input.close();
            check(prefix + ".read-after-close", readFails(input),
                    "read survived close");
            check(prefix + ".code.after-input-close",
                    operation.getResponseCode() == ResponseCodes.OBEX_HTTP_OK,
                    "input close discarded the response code");
            HeaderSet received = operation.getReceivedHeaders();
            check(prefix + ".header.after-input-close",
                    "get-reply".equals(received.getHeader(HeaderSet.NAME)),
                    "input close discarded the response headers");

            check(prefix + ".next-operation-before-op-close",
                    nextOperationFails(client),
                    "input close released the Operation too early");
            operation.close();
            check(prefix + ".next-operation",
                    client.delete(null).getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK,
                    "operation close left the session busy");

            check(prefix + ".raw-reopen-after", openInputFails(operation),
                    "openInputStream survived close");
            check(prefix + ".data-reopen-after", openDataInputFails(operation),
                    "openDataInputStream survived close");
        } finally {
            close(client, server, pair);
        }
    }

    private static void clientPutOutputLifecycle(boolean dataFirst)
            throws Exception {
        String prefix = dataFirst ? "put.data" : "put.raw";
        StreamConnection[] pair = Loopback.pair();
        Handler handler = new Handler(Handler.PUT_COLLECT);
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 255,
                new ObexAuthTestPrimitive());
        ServerSessionImpl server = new ServerSessionImpl(pair[1], 255,
                handler, null, 7L, new ObexAuthTestPrimitive());
        server.start();
        try {
            check(prefix + ".connect", client.connect(null).getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "connect failed");
            HeaderSet request = client.createHeaderSet();
            request.setHeader(HeaderSet.NAME, "p");
            Operation operation = client.put(request);
            OutputStream output = dataFirst
                    ? operation.openDataOutputStream()
                    : operation.openOutputStream();

            check(prefix + ".raw-reopen-before", openOutputFails(operation),
                    "raw output reopened before close");
            check(prefix + ".data-reopen-before",
                    openDataOutputFails(operation),
                    "data output reopened before close");

            expectWriteIoobe(prefix + ".index.negative", output,
                    new byte[20], -1, 1);
            expectWriteIoobe(prefix + ".index.length-negative", output,
                    new byte[20], 0, -1);
            expectWriteIoobe(prefix + ".index.zero-past-end", output,
                    new byte[20], 21, 0);
            expectWriteIoobe(prefix + ".index.overrun", output,
                    new byte[260], 0, 270);
            output.write(PUT_BODY);
            output.close();

            check(prefix + ".code", operation.getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "PUT failed");
            check(prefix + ".server.body",
                    TestWire.same(handler.putBody, PUT_BODY),
                    "server body differs: " + handler.putBody.length);
            check(prefix + ".server.failure", handler.putFailure == null,
                    "handler failure=" + handler.putFailure);
            HeaderSet received = operation.getReceivedHeaders();
            check(prefix + ".header", "r".equals(
                    received.getHeader(HeaderSet.NAME)),
                    "missing PUT response header");

            check(prefix + ".raw-reopen-after", openOutputFails(operation),
                    "openOutputStream survived close");
            check(prefix + ".data-reopen-after",
                    openDataOutputFails(operation),
                    "openDataOutputStream survived close");
            operation.close();
        } finally {
            close(client, server, pair);
        }
    }

    private static void serverPutInputClose(boolean dataStream)
            throws Exception {
        String prefix = dataStream ? "put.close.data" : "put.close.raw";
        StreamConnection[] pair = Loopback.pair();
        Handler handler = new Handler(dataStream ? Handler.PUT_CLOSE_DATA
                : Handler.PUT_CLOSE_RAW);
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 255,
                new ObexAuthTestPrimitive());
        ServerSessionImpl server = new ServerSessionImpl(pair[1], 255,
                handler, null, 7L, new ObexAuthTestPrimitive());
        server.start();
        try {
            check(prefix + ".connect", client.connect(null).getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "connect failed");
            HeaderSet request = client.createHeaderSet();
            request.setHeader(HeaderSet.NAME, "b");
            Operation operation = client.put(request);
            OutputStream output = operation.openOutputStream();
            output.write(LARGE_PUT_BODY);
            output.close();

            check(prefix + ".code", operation.getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "PUT failed");
            check(prefix + ".raw-before", handler.rawInputBefore,
                    "raw input reopened before close");
            check(prefix + ".data-before", handler.dataInputBefore,
                    "data input reopened before close");
            check(prefix + ".raw-after", handler.rawInputAfter,
                    "raw input reopened after close");
            check(prefix + ".data-after", handler.dataInputAfter,
                    "data input reopened after close");
            check(prefix + ".method", handler.methodAfterClose,
                    "Operation method failed after input close");
            check(prefix + ".sendHeaders", handler.headersSent,
                    "sendHeaders failed after input close: "
                    + handler.putFailure);
            HeaderSet received = operation.getReceivedHeaders();
            check(prefix + ".header", "after-input-close".equals(
                    received.getHeader(HeaderSet.NAME)),
                    "missing header sent after input close");
            operation.close();
        } finally {
            close(client, server, pair);
        }
    }

    private static void serverPutFinalHeaders() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        Handler handler = new Handler(Handler.PUT_CLOSE_FINAL);
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 255,
                new ObexAuthTestPrimitive());
        ServerSessionImpl server = new ServerSessionImpl(pair[1], 255,
                handler, null, 7L, new ObexAuthTestPrimitive());
        server.start();
        try {
            check("put.final.connect", client.connect(null).getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "connect failed");
            HeaderSet request = client.createHeaderSet();
            request.setHeader(HeaderSet.NAME, "f");
            Operation operation = client.put(request);
            OutputStream output = operation.openOutputStream();
            output.write(PUT_BODY);
            output.close();

            check("put.final.code", operation.getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "short final PUT failed");
            check("put.final.sendHeaders", handler.headersSent,
                    "sendHeaders failed on short final PUT: "
                    + handler.putFailure);
            HeaderSet received = operation.getReceivedHeaders();
            check("put.final.header", "final-after-close".equals(
                    received.getHeader(HeaderSet.NAME)),
                    "final response lost the headers");
            operation.close();
        } finally {
            close(client, server, pair);
        }
    }

    private static void serverPutInputIndex() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        Handler handler = new Handler(Handler.PUT_INDEX);
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 255,
                new ObexAuthTestPrimitive());
        ServerSessionImpl server = new ServerSessionImpl(pair[1], 255,
                handler, null, 7L, new ObexAuthTestPrimitive());
        server.start();
        try {
            check("index.connect", client.connect(null).getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "connect failed");
            HeaderSet request = client.createHeaderSet();
            request.setHeader(HeaderSet.NAME, "i");
            Operation operation = client.put(request);
            OutputStream output = operation.openOutputStream();
            output.write(PUT_BODY);
            output.close();

            check("index.code", operation.getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "PUT failed");
            check("index.rejected", handler.indexRejected,
                    "invalid read did not throw IndexOutOfBoundsException");
            check("index.body", TestWire.same(handler.putBody, PUT_BODY),
                    "invalid read consumed body bytes: "
                    + handler.putBody.length);
            check("index.failure", handler.putFailure == null,
                    "handler failure=" + handler.putFailure);
            operation.close();
        } finally {
            close(client, server, pair);
        }
    }

    private static void serverGetOutputOnce(boolean dataFirst)
            throws Exception {
        String prefix = dataFirst ? "get.out.data" : "get.out.raw";
        StreamConnection[] pair = Loopback.pair();
        Handler handler = new Handler(dataFirst ? Handler.GET_CLOSE_DATA
                : Handler.GET_CLOSE_RAW);
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 255,
                new ObexAuthTestPrimitive());
        ServerSessionImpl server = new ServerSessionImpl(pair[1], 255,
                handler, null, 7L, new ObexAuthTestPrimitive());
        server.start();
        try {
            check(prefix + ".connect", client.connect(null).getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "connect failed");
            Operation operation = client.get(null);
            InputStream input = operation.openInputStream();
            byte[] body = TestWire.readAll(input);
            check(prefix + ".body", TestWire.same(body, GET_BODY),
                    "GET body differs");
            check(prefix + ".code", operation.getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "GET failed");
            check(prefix + ".raw-before", handler.rawOutputBefore,
                    "raw output reopened before close");
            check(prefix + ".data-before", handler.dataOutputBefore,
                    "data output reopened before close");
            check(prefix + ".raw-after", handler.rawOutputAfter,
                    "raw output reopened after close");
            check(prefix + ".data-after", handler.dataOutputAfter,
                    "data output reopened after close");
            check(prefix + ".method", handler.methodAfterClose,
                    "Operation method failed after output close");
            check(prefix + ".failure", handler.getFailure == null,
                    "handler failure=" + handler.getFailure);
            operation.close();
        } finally {
            close(client, server, pair);
        }
    }

    private static void clientGetRequestBody(boolean dataStream)
            throws Exception {
        String prefix = dataStream ? "req.data" : "req.raw";
        StreamConnection[] pair = Loopback.pair();
        GetHandler handler = new GetHandler(false);
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 255,
                new ObexAuthTestPrimitive());
        ServerSessionImpl server = new ServerSessionImpl(pair[1], 255,
                handler, null, 7L, new ObexAuthTestPrimitive());
        server.start();
        try {
            check(prefix + ".connect", client.connect(null).getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "connect failed");
            HeaderSet request = client.createHeaderSet();
            request.setHeader(HeaderSet.NAME, "get-request");
            Operation operation = client.get(request);
            OutputStream output = dataStream
                    ? operation.openDataOutputStream()
                    : operation.openOutputStream();

            HeaderSet extra = client.createHeaderSet();
            extra.setHeader(HeaderSet.DESCRIPTION, "get-body-header");
            operation.sendHeaders(extra);

            output.write(GET_REQUEST_BODY);
            output.flush();
            output.close();

            check(prefix + ".output.second-raw",
                    expectOutputIOException(operation, false), "raw reopen");
            check(prefix + ".output.second-data",
                    expectOutputIOException(operation, true), "data reopen");

            InputStream input = dataStream
                    ? operation.openDataInputStream()
                    : operation.openInputStream();
            byte[] response = TestWire.readAll(input);
            check(prefix + ".response.body",
                    TestWire.same(response, RESPONSE_BODY),
                    "length=" + response.length);
            check(prefix + ".response.eof", input.read() == -1, "missing EOF");
            check(prefix + ".response.code",
                    operation.getResponseCode() == ResponseCodes.OBEX_HTTP_OK,
                    "code differs");
            operation.close();

            check(prefix + ".server.request.body",
                    TestWire.same(handler.requestBody, GET_REQUEST_BODY),
                    "length=" + handler.requestBody.length);
            check(prefix + ".server.request.header",
                    "get-body-header".equals(handler.description),
                    "description=" + handler.description);
            check(prefix + ".server.input.second-raw", handler.secondRaw,
                    "raw reopen");
            check(prefix + ".server.input.second-data", handler.secondData,
                    "data reopen");
            check(prefix + ".server.failure", handler.failure == null,
                    "failure=" + handler.failure);
        } finally {
            close(client, server, pair);
        }
    }

    private static void serverGetEarlyResponse() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        GetHandler handler = new GetHandler(true);
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 255,
                new ObexAuthTestPrimitive());
        ServerSessionImpl server = new ServerSessionImpl(pair[1], 255,
                handler, null, 7L, new ObexAuthTestPrimitive());
        server.start();
        try {
            check("early.connect", client.connect(null).getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "connect failed");
            Operation operation = client.get(null);
            OutputStream output = operation.openOutputStream();
            output.write(GET_REQUEST_BODY);
            output.flush();
            output.close();

            InputStream input = operation.openInputStream();
            byte[] response = TestWire.readAll(input);
            check("early.response.body", TestWire.same(response, EARLY_BODY),
                    "length=" + response.length);
            check("early.response.eof", input.read() == -1, "missing EOF");
            check("early.response.code",
                    operation.getResponseCode() == ResponseCodes.OBEX_HTTP_OK,
                    "code differs");
            HeaderSet received = operation.getReceivedHeaders();
            check("early.response.header", "early".equals(
                    received.getHeader(HeaderSet.NAME)),
                    "early header lost");
            operation.close();

            check("early.server.request.body",
                    TestWire.same(handler.requestBody, GET_REQUEST_BODY),
                    "length=" + handler.requestBody.length);
            check("early.server.failure", handler.failure == null,
                    "failure=" + handler.failure);
        } finally {
            close(client, server, pair);
        }
    }

    private static void serverGetEarlyFlushDrain() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        FlushGetHandler handler = new FlushGetHandler();
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 255,
                new ObexAuthTestPrimitive());
        ServerSessionImpl server = new ServerSessionImpl(pair[1], 255,
                handler, null, 7L, new ObexAuthTestPrimitive());
        server.start();
        try {
            check("earlyflush.connect", client.connect(null).getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "connect failed");
            Operation operation = client.get(null);
            OutputStream output = operation.openOutputStream();
            output.write(GET_REQUEST_BODY);
            output.flush();
            output.close();

            InputStream input = operation.openInputStream();
            byte[] response = TestWire.readAll(input);
            check("earlyflush.response.body",
                    TestWire.same(response, FLUSH_BODY),
                    "length=" + response.length);
            check("earlyflush.response.eof", input.read() == -1, "missing EOF");
            check("earlyflush.response.code",
                    operation.getResponseCode() == ResponseCodes.OBEX_HTTP_OK,
                    "code differs");
            HeaderSet received = operation.getReceivedHeaders();
            check("earlyflush.response.header", "early-flush".equals(
                    received.getHeader(HeaderSet.NAME)),
                    "early flush header lost");
            operation.close();
            check("earlyflush.server.failure", handler.failure == null,
                    "failure=" + handler.failure);
        } finally {
            close(client, server, pair);
        }
    }

    private static void serverGetLargeResponse(boolean drainRequest)
            throws Exception {
        String prefix = drainRequest ? "large.drain" : "large.normal";
        StreamConnection[] pair = Loopback.pair();
        LargeGetHandler handler = new LargeGetHandler(drainRequest);
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 255,
                new ObexAuthTestPrimitive());
        ServerSessionImpl server = new ServerSessionImpl(pair[1], 255,
                handler, null, 7L, new ObexAuthTestPrimitive());
        server.start();
        try {
            check(prefix + ".connect", client.connect(null).getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "connect failed");
            Operation operation = client.get(null);
            if (drainRequest) {
                OutputStream output = operation.openOutputStream();
                output.write(GET_REQUEST_BODY);
                output.flush();
                output.close();
            }
            InputStream input = operation.openInputStream();
            byte[] body = TestWire.readAll(input);
            check(prefix + ".body", TestWire.same(body, LARGE_BODY),
                    "length=" + body.length);
            check(prefix + ".eof", input.read() == -1, "missing EOF");
            check(prefix + ".code",
                    operation.getResponseCode() == ResponseCodes.OBEX_HTTP_OK,
                    "code differs");
            operation.close();
            check(prefix + ".server.failure", handler.failure == null,
                    "failure=" + handler.failure);
        } finally {
            close(client, server, pair);
        }
    }

    private static void serverGetLargeEarlyStream() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        LargeGetHandler handler = new LargeGetHandler(false);
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 255,
                new ObexAuthTestPrimitive());
        ServerSessionImpl server = new ServerSessionImpl(pair[1], 255,
                handler, null, 7L, new ObexAuthTestPrimitive());
        server.start();
        try {
            check("large.early.connect", client.connect(null).getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "connect failed");
            Operation operation = client.get(null);
            final OutputStream output = operation.openOutputStream();
            final Signal go = new Signal();
            final Throwable[] writerResult = new Throwable[1];
            Thread writer = new Thread(new Runnable() {
                public void run() {
                    try {
                        output.write(slice(GET_REQUEST_BODY, 0, 100));
                        output.flush();
                        /*
                         * Wait until the test has observed response data.
                         * In the old model no response body is sent before
                         * the final request, so the observation times out.
                         */
                        go.await(30000L);
                        output.write(slice(GET_REQUEST_BODY, 100,
                                GET_REQUEST_BODY.length));
                        output.close();
                    } catch (Throwable failure) {
                        writerResult[0] = failure;
                    }
                }
            }, "large-early-writer");
            writer.start();

            boolean early = awaitBufferedBody(operation, 5000L);
            check("large.early.body-before-final", early,
                    "response body was not available before the request end");
            go.set();
            check("large.early.writer", await(writer),
                    "writer still alive");
            check("large.early.writer.failure", writerResult[0] == null,
                    "writer failure=" + writerResult[0]);

            InputStream input = operation.openInputStream();
            byte[] body = TestWire.readAll(input);
            check("large.early.response.body",
                    TestWire.same(body, LARGE_BODY),
                    "length=" + body.length);
            check("large.early.response.eof", input.read() == -1,
                    "missing EOF");
            check("large.early.response.code",
                    operation.getResponseCode() == ResponseCodes.OBEX_HTTP_OK,
                    "code differs");
            operation.close();
            check("large.early.server.failure", handler.failure == null,
                    "failure=" + handler.failure);
        } finally {
            close(client, server, pair);
        }
    }

    private static boolean awaitBufferedBody(Operation operation,
            long timeout) {
        long deadline = System.currentTimeMillis() + timeout;
        while (System.currentTimeMillis() < deadline) {
            if (((OperationImpl) operation).bufferedBodyChunks() > 0) {
                return true;
            }
            try {
                Thread.sleep(10L);
            } catch (InterruptedException ignored) {
            }
        }
        return ((OperationImpl) operation).bufferedBodyChunks() > 0;
    }

    private static void clientPutResponseBody() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        PutHandler handler = new PutHandler();
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 255,
                new ObexAuthTestPrimitive());
        ServerSessionImpl server = new ServerSessionImpl(pair[1], 255,
                handler, null, 7L, new ObexAuthTestPrimitive());
        server.start();
        try {
            check("putresp.connect", client.connect(null).getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "connect failed");
            HeaderSet request = client.createHeaderSet();
            request.setHeader(HeaderSet.NAME, "put-request");
            Operation operation = client.put(request);
            OutputStream output = operation.openOutputStream();
            output.write(PUT_BODY);
            output.close();

            int code = operation.getResponseCode();
            check("putresp.code-before-body",
                    code == ResponseCodes.OBEX_HTTP_CREATED, "code=" + code);

            InputStream input = operation.openInputStream();
            check("putresp.input.second-raw",
                    expectInputIOException(operation, false), "raw reopen");
            check("putresp.input.second-data",
                    expectInputIOException(operation, true), "data reopen");
            byte[] response = TestWire.readAll(input);
            check("putresp.body", TestWire.same(response, RESPONSE_BODY),
                    "length=" + response.length);
            check("putresp.eof", input.read() == -1, "missing EOF");
            input.close();
            check("putresp.code-after-input-close",
                    operation.getResponseCode()
                    == ResponseCodes.OBEX_HTTP_CREATED,
                    "input close discarded the response code");
            operation.close();

            check("putresp.server.request.body",
                    TestWire.same(handler.requestBody, PUT_BODY),
                    "length=" + handler.requestBody.length);
            check("putresp.server.output.second-raw", handler.secondRaw,
                    "raw reopen");
            check("putresp.server.output.second-data", handler.secondData,
                    "data reopen");
            check("putresp.server.failure", handler.failure == null,
                    "failure=" + handler.failure);
        } finally {
            close(client, server, pair);
        }
    }

    private static void clientPutSkipsContinueBody() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        RawPeer peer = new RawPeer(pair[1], RawPeer.PUT_CONTINUE_BODY);
        Thread thread = new Thread(peer, "put-continue-peer");
        thread.start();
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 255,
                new ObexAuthTestPrimitive());
        try {
            check("putcont.connect", client.connect(null).getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "connect failed");
            HeaderSet request = client.createHeaderSet();
            request.setHeader(HeaderSet.NAME, "put-continue");
            Operation operation = client.put(request);
            InputStream input = operation.openInputStream();
            byte[] body = TestWire.readAll(input);
            check("putcont.body", TestWire.same(body, RESPONSE_BODY),
                    "length=" + body.length);
            check("putcont.eof", input.read() == -1, "missing EOF");
            check("putcont.code",
                    operation.getResponseCode() == ResponseCodes.OBEX_HTTP_OK,
                    "code differs");
            input.close();
            check("putcont.code-after-close",
                    operation.getResponseCode() == ResponseCodes.OBEX_HTTP_OK,
                    "input close discarded the code");
            operation.close();
            check("putcont.peer", await(thread), "peer still alive");
            check("putcont.peer.failure", peer.failure == null,
                    "peer failure=" + peer.failure);
        } finally {
            close(client, null, pair);
            if (thread.isAlive()) {
                try { pair[0].close(); } catch (IOException ignored) { }
            }
        }
    }

    private static void clientGetTerminalEndsWrites() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        RawPeer peer = new RawPeer(pair[1], RawPeer.GET_TERMINAL);
        Thread thread = new Thread(peer, "get-terminal-peer");
        thread.start();
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 255,
                new ObexAuthTestPrimitive());
        try {
            check("term.connect", client.connect(null).getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "connect failed");
            HeaderSet request = client.createHeaderSet();
            request.setHeader(HeaderSet.NAME, "get-terminal");
            Operation operation = client.get(request);
            OutputStream output = operation.openOutputStream();
            try {
                output.write(GET_BODY);
                output.flush();
                check("term.flush", false, "terminal response was ignored");
            } catch (IOException expected) {
                check("term.flush", true, "");
            }
            check("term.single-write", writeFails(output),
                    "a later single write was accepted");
            final OutputStream bulk = output;
            Thread writer = new Thread(new Runnable() {
                public void run() {
                    try {
                        bulk.write(TestWire.payload(1200, 1));
                    } catch (IOException expected) {
                    }
                }
            }, "get-terminal-writer");
            writer.start();
            check("term.bulk-write", await(writer), "bulk write did not end");
            check("term.peer", await(thread), "peer still alive");
            check("term.peer.failure", peer.failure == null,
                    "peer failure=" + peer.failure);
            operation.close();
        } finally {
            close(client, null, pair);
        }
    }

    private static void clientGetHeaderRefusal() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        RawPeer peer = new RawPeer(pair[1], RawPeer.GET_REFUSE_HEADERS);
        Thread thread = new Thread(peer, "get-header-refusal-peer");
        thread.start();
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 255,
                new ObexAuthTestPrimitive());
        try {
            check("hdr.connect", client.connect(null).getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "connect failed");
            HeaderSet request = client.createHeaderSet();
            request.setHeader(HeaderSet.NAME, "get-header-refusal");
            Operation operation = client.get(request);
            final OutputStream output = operation.openOutputStream();
            HeaderSet extra = client.createHeaderSet();
            extra.setHeader(HeaderSet.DESCRIPTION, "refused");
            operation.sendHeaders(extra);

            final Throwable[] writerResult = new Throwable[1];
            Thread writer = new Thread(new Runnable() {
                public void run() {
                    try {
                        /*
                         * The current call must end. The request headers are
                         * refused before any body packet, so flushPut() must
                         * not return with a full buffer for the loop to
                         * retry.
                         */
                        output.write(TestWire.payload(1200, 2));
                    } catch (Throwable failure) {
                        writerResult[0] = failure;
                    }
                }
            }, "get-header-refusal-writer");
            writer.start();
            check("hdr.write.finished", await(writer),
                    "bulk write did not end");
            if (writer.isAlive()) {
                pair[0].close();
                pair[1].close();
                await(writer);
            }
            check("hdr.write.failed",
                    writerResult[0] instanceof IOException,
                    "result=" + writerResult[0]);
            check("hdr.peer", await(thread), "peer still alive");
            check("hdr.peer.failure", peer.failure == null,
                    "peer failure=" + peer.failure);
            check("hdr.peer.refused", peer.refusalSeen,
                    "the header request was not refused");
            operation.close();
        } finally {
            close(client, null, pair);
            if (thread.isAlive()) {
                try { pair[0].close(); } catch (IOException ignored) { }
            }
        }
    }

    private static void serverGetRequestClose() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        Handler handler = new Handler(Handler.GET_INPUT_CLOSE);
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 255,
                new ObexAuthTestPrimitive());
        ServerSessionImpl server = new ServerSessionImpl(pair[1], 255,
                handler, null, 7L, new ObexAuthTestPrimitive());
        server.start();
        try {
            check("getin.connect", client.connect(null).getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "connect failed");
            Operation operation = client.get(null);
            InputStream input = operation.openInputStream();
            byte[] body = TestWire.readAll(input);
            check("getin.body", TestWire.same(body, GET_BODY),
                    "body differs");
            check("getin.code", operation.getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "GET failed");
            check("getin.method", handler.methodAfterClose,
                    "Operation method failed after request input close");
            check("getin.failure", handler.getFailure == null,
                    "handler failure=" + handler.getFailure);
            operation.close();
        } finally {
            close(client, server, pair);
        }
    }

    private static void serverPutOutputClosedWrite() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        Handler handler = new Handler(Handler.PUT_OUTPUT_CLOSE);
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 255,
                new ObexAuthTestPrimitive());
        ServerSessionImpl server = new ServerSessionImpl(pair[1], 255,
                handler, null, 7L, new ObexAuthTestPrimitive());
        server.start();
        try {
            check("putout.connect", client.connect(null).getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "connect failed");
            HeaderSet request = client.createHeaderSet();
            request.setHeader(HeaderSet.NAME, "put-output-close");
            Operation operation = client.put(request);
            OutputStream output = operation.openOutputStream();
            output.write(PUT_BODY);
            output.close();
            check("putout.code", operation.getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "PUT failed");
            InputStream input = operation.openInputStream();
            byte[] body = TestWire.readAll(input);
            check("putout.body", TestWire.same(body, RESPONSE_BODY),
                    "length=" + body.length);
            check("putout.closed-write", handler.closedWriteRejected,
                    "write to a closed PUT output was accepted");
            check("putout.failure", handler.putFailure == null,
                    "handler failure=" + handler.putFailure);
            operation.close();
        } finally {
            close(client, server, pair);
        }
    }

    private static void preservedForms() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        FormsHandler handler = new FormsHandler();
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 255,
                new ObexAuthTestPrimitive());
        ServerSessionImpl server = new ServerSessionImpl(pair[1], 255,
                handler, null, 7L, new ObexAuthTestPrimitive());
        server.start();
        try {
            check("forms.connect", client.connect(null).getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "connect failed");

            HeaderSet delete = client.createHeaderSet();
            delete.setHeader(HeaderSet.NAME, "delete-me");
            int deleteCode = client.delete(delete).getResponseCode();
            check("forms.delete.code", deleteCode == ResponseCodes.OBEX_HTTP_OK,
                    "code=" + deleteCode);
            check("forms.delete.callback", handler.deletes == 1,
                    "deletes=" + handler.deletes);

            HeaderSet create = client.createHeaderSet();
            create.setHeader(HeaderSet.NAME, "create-empty");
            Operation empty = client.put(create);
            empty.openOutputStream().close();
            int emptyCode = empty.getResponseCode();
            check("forms.create-empty.code",
                    emptyCode == ResponseCodes.OBEX_HTTP_OK,
                    "code=" + emptyCode);
            check("forms.create-empty.callback", handler.createEmpty,
                    "empty PUT callback differs");
            empty.close();

            HeaderSet get = client.createHeaderSet();
            get.setHeader(HeaderSet.NAME, "normal-get");
            Operation normal = client.get(get);
            InputStream input = normal.openInputStream();
            byte[] body = TestWire.readAll(input);
            check("forms.get.body", TestWire.same(body, FormsHandler.GET_BODY),
                    "length=" + body.length);
            check("forms.get.eof", input.read() == -1, "missing EOF");
            check("forms.get.code",
                    normal.getResponseCode() == ResponseCodes.OBEX_HTTP_OK,
                    "code differs");
            normal.close();
            check("forms.failure", handler.failure == null,
                    "failure=" + handler.failure);
        } finally {
            close(client, server, pair);
        }
    }

    private static void abortPreserved() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        FormsHandler handler = new FormsHandler();
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 255,
                new ObexAuthTestPrimitive());
        ServerSessionImpl server = new ServerSessionImpl(pair[1], 255,
                handler, null, 7L, new ObexAuthTestPrimitive());
        server.start();
        try {
            check("abort.connect", client.connect(null).getResponseCode()
                    == ResponseCodes.OBEX_HTTP_OK, "connect failed");
            Operation operation = client.get(null);
            OutputStream output = operation.openOutputStream();
            output.write(TestWire.payload(16, 1));
            operation.abort();
            check("abort.confirmed", true, "no exception");
            int code = client.delete(null).getResponseCode();
            check("abort.session-reuse", code == ResponseCodes.OBEX_HTTP_OK,
                    "code=" + code);
        } finally {
            close(client, server, pair);
        }
    }

    private static final class Handler extends ServerRequestHandler {
        static final int GET_REPLY = 0;
        static final int PUT_COLLECT = 1;
        static final int PUT_CLOSE_RAW = 2;
        static final int PUT_CLOSE_DATA = 3;
        static final int PUT_CLOSE_FINAL = 4;
        static final int PUT_INDEX = 5;
        static final int GET_CLOSE_RAW = 6;
        static final int GET_CLOSE_DATA = 7;
        static final int GET_INPUT_CLOSE = 8;
        static final int PUT_OUTPUT_CLOSE = 9;

        private final int mode;
        volatile byte[] putBody = new byte[0];
        volatile boolean headersSent;
        volatile boolean rawInputBefore;
        volatile boolean dataInputBefore;
        volatile boolean rawInputAfter;
        volatile boolean dataInputAfter;
        volatile boolean rawOutputBefore;
        volatile boolean dataOutputBefore;
        volatile boolean rawOutputAfter;
        volatile boolean dataOutputAfter;
        volatile boolean indexRejected;
        volatile boolean methodAfterClose;
        volatile boolean closedWriteRejected;
        volatile String putFailure;
        volatile String getFailure;

        Handler(int mode) {
            this.mode = mode;
        }

        public int onGet(Operation operation) {
            try {
                if (mode == GET_CLOSE_RAW || mode == GET_CLOSE_DATA) {
                    OutputStream output = mode == GET_CLOSE_DATA
                            ? operation.openDataOutputStream()
                            : operation.openOutputStream();
                    rawOutputBefore = openOutputFails(operation);
                    dataOutputBefore = openDataOutputFails(operation);
                    output.write(GET_BODY);
                    output.close();
                    rawOutputAfter = openOutputFails(operation);
                    dataOutputAfter = openDataOutputFails(operation);
                    methodAfterClose = operation.getReceivedHeaders() != null;
                    return ResponseCodes.OBEX_HTTP_OK;
                }
                if (mode == GET_INPUT_CLOSE) {
                    InputStream request = operation.openInputStream();
                    request.read();
                    request.close();
                    methodAfterClose = operation.getReceivedHeaders() != null;
                    OutputStream output = operation.openOutputStream();
                    output.write(GET_BODY);
                    output.close();
                    return ResponseCodes.OBEX_HTTP_OK;
                }
                HeaderSet reply = createHeaderSet();
                reply.setHeader(HeaderSet.NAME, "get-reply");
                operation.sendHeaders(reply);
                OutputStream output = operation.openOutputStream();
                output.write(GET_BODY);
                output.close();
                return ResponseCodes.OBEX_HTTP_OK;
            } catch (IOException failure) {
                getFailure = failure.toString();
                return ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
            } catch (RuntimeException failure) {
                getFailure = failure.toString();
                return ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
            }
        }

        public int onDelete(HeaderSet request, HeaderSet reply) {
            return ResponseCodes.OBEX_HTTP_OK;
        }

        public int onPut(Operation operation) {
            try {
                if (mode == PUT_COLLECT) {
                    putBody = TestWire.readAll(operation.openInputStream());
                    HeaderSet reply = createHeaderSet();
                    reply.setHeader(HeaderSet.NAME, "r");
                    operation.sendHeaders(reply);
                } else if (mode == PUT_INDEX) {
                    InputStream input = operation.openInputStream();
                    try {
                        input.read(new byte[2], 1, 2);
                    } catch (IndexOutOfBoundsException expected) {
                        indexRejected = true;
                    }
                    putBody = TestWire.readAll(input);
                } else if (mode == PUT_OUTPUT_CLOSE) {
                    putBody = TestWire.readAll(operation.openInputStream());
                    OutputStream output = operation.openOutputStream();
                    output.write(RESPONSE_BODY);
                    output.close();
                    try {
                        output.write(1);
                    } catch (IOException expected) {
                        closedWriteRejected = true;
                    }
                } else {
                    InputStream input = mode == PUT_CLOSE_DATA
                            ? operation.openDataInputStream()
                            : operation.openInputStream();
                    rawInputBefore = openInputFails(operation);
                    dataInputBefore = openDataInputFails(operation);
                    input.read();
                    input.close();
                    rawInputAfter = openInputFails(operation);
                    dataInputAfter = openDataInputFails(operation);
                    methodAfterClose = operation.getReceivedHeaders() != null;
                    HeaderSet reply = createHeaderSet();
                    reply.setHeader(HeaderSet.NAME,
                            mode == PUT_CLOSE_FINAL
                            ? "final-after-close" : "after-input-close");
                    operation.sendHeaders(reply);
                    headersSent = true;
                }
                return ResponseCodes.OBEX_HTTP_OK;
            } catch (IOException failure) {
                putFailure = failure.toString();
                return ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
            } catch (RuntimeException failure) {
                putFailure = failure.toString();
                return ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
            }
        }
    }

    private static final class GetHandler extends ServerRequestHandler {
        private final boolean early;
        byte[] requestBody = new byte[0];
        String description;
        boolean secondRaw;
        boolean secondData;
        String failure;

        GetHandler(boolean early) {
            this.early = early;
        }

        public int onGet(Operation operation) {
            try {
                if (early) {
                    HeaderSet reply = createHeaderSet();
                    reply.setHeader(HeaderSet.NAME, "early");
                    operation.sendHeaders(reply);
                    OutputStream output = operation.openOutputStream();
                    output.write(EARLY_BODY);
                    output.close();
                }
                InputStream input = operation.openInputStream();
                requestBody = TestWire.readAll(input);
                secondRaw = expectInputIOException(operation, false);
                secondData = expectInputIOException(operation, true);
                HeaderSet received = operation.getReceivedHeaders();
                description = (String) received.getHeader(HeaderSet.DESCRIPTION);
                if (!early) {
                    OutputStream output = operation.openOutputStream();
                    output.write(RESPONSE_BODY);
                    output.close();
                }
                return ResponseCodes.OBEX_HTTP_OK;
            } catch (IOException failure) {
                this.failure = failure.toString();
                return ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
            } catch (RuntimeException failure) {
                this.failure = failure.toString();
                return ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
            }
        }
    }

    private static final class FlushGetHandler extends ServerRequestHandler {
        String failure;

        public int onGet(Operation operation) {
            try {
                HeaderSet reply = createHeaderSet();
                reply.setHeader(HeaderSet.NAME, "early-flush");
                operation.sendHeaders(reply);
                OutputStream output = operation.openOutputStream();
                output.write(FLUSH_BODY);
                /*
                 * Explicit flush before reading the request body. The
                 * server moves into the response phase and drains the
                 * request itself; the handler does not read the input.
                 */
                output.flush();
                output.close();
                return ResponseCodes.OBEX_HTTP_OK;
            } catch (IOException failure) {
                this.failure = failure.toString();
                return ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
            } catch (RuntimeException failure) {
                this.failure = failure.toString();
                return ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
            }
        }
    }

    private static final class LargeGetHandler extends ServerRequestHandler {
        private final boolean drainRequest;
        String failure;

        LargeGetHandler(boolean drainRequest) {
            this.drainRequest = drainRequest;
        }

        public int onGet(Operation operation) {
            try {
                /*
                 * Deliberately do not read the request input in the drain
                 * case. The response writer must move into the response phase
                 * and drain the request itself, without buffering the whole
                 * response or request.
                 */
                OutputStream output = operation.openOutputStream();
                output.write(LARGE_BODY);
                output.close();
                return ResponseCodes.OBEX_HTTP_OK;
            } catch (IOException failure) {
                this.failure = failure.toString();
                return ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
            } catch (RuntimeException failure) {
                this.failure = failure.toString();
                return ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
            }
        }
    }

    private static final class PutHandler extends ServerRequestHandler {
        byte[] requestBody = new byte[0];
        boolean secondRaw;
        boolean secondData;
        String failure;

        public int onPut(Operation operation) {
            try {
                DataInputStream input = operation.openDataInputStream();
                requestBody = TestWire.readAll(input);
                DataOutputStream output = operation.openDataOutputStream();
                output.write(RESPONSE_BODY);
                output.close();
                secondRaw = expectOutputIOException(operation, false);
                secondData = expectOutputIOException(operation, true);
                HeaderSet reply = createHeaderSet();
                reply.setHeader(HeaderSet.NAME, "put-reply");
                operation.sendHeaders(reply);
                return ResponseCodes.OBEX_HTTP_CREATED;
            } catch (IOException failure) {
                this.failure = failure.toString();
                return ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
            } catch (RuntimeException failure) {
                this.failure = failure.toString();
                return ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
            }
        }
    }

    private static final class FormsHandler extends ServerRequestHandler {
        static final byte[] GET_BODY = { 0x51, 0x52, 0x53 };
        int deletes;
        boolean createEmpty;
        String failure;

        public int onDelete(HeaderSet request, HeaderSet reply) {
            deletes++;
            return ResponseCodes.OBEX_HTTP_OK;
        }

        public int onPut(Operation operation) {
            try {
                InputStream input = operation.openInputStream();
                int count = 0;
                while (input.read() != -1) {
                    count++;
                }
                if (count == 0) {
                    createEmpty = true;
                }
                return ResponseCodes.OBEX_HTTP_OK;
            } catch (IOException failure) {
                this.failure = failure.toString();
                return ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
            }
        }

        public int onGet(Operation operation) {
            try {
                if (operation.getReceivedHeaders() == null) {
                    failure = "GET received headers are null";
                    return ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
                }
                OutputStream output = operation.openOutputStream();
                output.write(GET_BODY);
                output.close();
                return ResponseCodes.OBEX_HTTP_OK;
            } catch (IOException failure) {
                this.failure = failure.toString();
                return ResponseCodes.OBEX_HTTP_INTERNAL_ERROR;
            }
        }
    }

    private static final class RawPeer implements Runnable {
        static final int PUT_CONTINUE_BODY = 0;
        static final int GET_TERMINAL = 1;
        static final int GET_REFUSE_HEADERS = 2;

        private final StreamConnection connection;
        private final int mode;
        volatile boolean refusalSeen;
        volatile Throwable failure;

        RawPeer(StreamConnection connection, int mode) {
            this.connection = connection;
            this.mode = mode;
        }

        public void run() {
            try {
                script();
            } catch (Throwable failure) {
                this.failure = failure;
            }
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
            if (mode == PUT_CONTINUE_BODY) {
                expect(input, 0x02);
                TestWire.writeResponse(output, 0x90,
                        TestWire.headerObject(TestWire.BODY,
                                new byte[] { 9, 9, 9 }));
                expect(input, 0x82);
                TestWire.writeResponse(output, ResponseCodes.OBEX_HTTP_OK,
                        TestWire.headerObject(TestWire.END_OF_BODY,
                                RESPONSE_BODY));
            } else if (mode == GET_REFUSE_HEADERS) {
                expect(input, 0x03);
                TestWire.writeResponse(output, 0x90);
                TestWire.Packet header = TestWire.readRequest(input);
                if (header == null || header.code != 0x03
                        || TestWire.hasBody(header)) {
                    throw new IOException("expected header-only GET");
                }
                refusalSeen = true;
                TestWire.writeResponse(output,
                        ResponseCodes.OBEX_HTTP_INTERNAL_ERROR);
            } else {
                expect(input, 0x03);
                TestWire.writeResponse(output, 0x90);
                expect(input, 0x03);
                TestWire.writeResponse(output,
                        ResponseCodes.OBEX_HTTP_INTERNAL_ERROR);
            }
        }

        private void expect(InputStream input, int code) throws IOException {
            TestWire.Packet packet = TestWire.readRequest(input);
            if (packet == null || packet.code != code) {
                throw new IOException("expected opcode 0x"
                        + Integer.toHexString(code));
            }
        }
    }

    private static boolean openInputFails(Operation operation) {
        try {
            operation.openInputStream();
            return false;
        } catch (IOException expected) {
            return true;
        }
    }

    private static boolean openDataInputFails(Operation operation) {
        try {
            operation.openDataInputStream();
            return false;
        } catch (IOException expected) {
            return true;
        }
    }

    private static boolean openOutputFails(Operation operation) {
        try {
            operation.openOutputStream();
            return false;
        } catch (IOException expected) {
            return true;
        }
    }

    private static boolean openDataOutputFails(Operation operation) {
        try {
            operation.openDataOutputStream();
            return false;
        } catch (IOException expected) {
            return true;
        }
    }

    private static boolean expectInputIOException(Operation operation,
            boolean data) {
        try {
            if (data) {
                operation.openDataInputStream();
            } else {
                operation.openInputStream();
            }
            return false;
        } catch (IOException expected) {
            return true;
        }
    }

    private static boolean expectOutputIOException(Operation operation,
            boolean data) {
        try {
            if (data) {
                operation.openDataOutputStream();
            } else {
                operation.openOutputStream();
            }
            return false;
        } catch (IOException expected) {
            return true;
        }
    }

    private static boolean readFails(InputStream input) {
        try {
            input.read();
            return false;
        } catch (IOException expected) {
            return true;
        }
    }

    private static boolean writeFails(OutputStream output) {
        try {
            output.write(1);
            return false;
        } catch (IOException expected) {
            return true;
        }
    }

    private static boolean nextOperationFails(ClientSessionImpl client) {
        try {
            client.delete(null);
            return false;
        } catch (IOException expected) {
            return true;
        }
    }

    private static void expectReadIoobe(String name, InputStream input,
            byte[] buffer, int offset, int length) {
        try {
            input.read(buffer, offset, length);
            check(name, false, "invalid read returned");
        } catch (IndexOutOfBoundsException expected) {
            check(name, true, "");
        } catch (IOException unexpected) {
            check(name, false, "IOException: " + unexpected);
        }
    }

    private static void expectWriteIoobe(String name, OutputStream output,
            byte[] buffer, int offset, int length) {
        try {
            output.write(buffer, offset, length);
            check(name, false, "invalid write returned");
        } catch (IndexOutOfBoundsException expected) {
            check(name, true, "");
        } catch (IOException unexpected) {
            check(name, false, "IOException: " + unexpected);
        }
    }

    private static int readFully(InputStream input, byte[] target)
            throws IOException {
        int total = 0;
        while (total < target.length) {
            int count = input.read(target, total, target.length - total);
            if (count < 0) {
                break;
            }
            total += count;
        }
        return total;
    }

    private static byte[] slice(byte[] source, int offset) {
        return slice(source, offset, source.length);
    }

    private static byte[] slice(byte[] source, int from, int to) {
        byte[] out = new byte[to - from];
        System.arraycopy(source, from, out, 0, out.length);
        return out;
    }

    private static final class Signal {
        private boolean set;

        synchronized void set() {
            set = true;
            notifyAll();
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

    private static void close(ClientSessionImpl client,
            ServerSessionImpl server, StreamConnection[] pair) {
        if (client != null) {
            try {
                client.close();
            } catch (IOException ignored) {
            }
        }
        if (server != null) {
            try {
                server.close();
            } catch (IOException ignored) {
            }
            try {
                server.awaitFinished(3000);
            } catch (InterruptedException ignored) {
            }
        }
        try {
            pair[0].close();
        } catch (IOException ignored) {
        }
        try {
            pair[1].close();
        } catch (IOException ignored) {
        }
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
}
