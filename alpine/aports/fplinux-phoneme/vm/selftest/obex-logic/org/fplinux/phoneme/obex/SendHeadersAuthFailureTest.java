// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import java.io.DataInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import javax.microedition.io.StreamConnection;
import javax.obex.Authenticator;
import javax.obex.HeaderSet;
import javax.obex.Operation;
import javax.obex.PasswordAuthentication;
import javax.obex.ResponseCodes;

/**
 * RED/green regression for a wrong response digest to a challenge sent through
 * Operation.sendHeaders() during a final GET.
 *
 * <p>JSR-82 1.1.1 section 12.5 requires an IOException for every later call on
 * that Operation and on streams obtained from it, including an already open
 * DataInputStream and available(). The transport remains reusable, the failed
 * challenge is finished, and the next setPath must still require
 * authentication and reject a bare 0xA0.</p>
 */
public final class SendHeadersAuthFailureTest {
    private static final String PASSWORD = "fplinux-obex";
    private static final long ID = 0x55667788L;
    private static int checks;
    private static int failures;

    private SendHeadersAuthFailureTest() {
    }

    public static int runAll() {
        checks = 0;
        failures = 0;
        try {
            scenario("ok", ResponseCodes.OBEX_HTTP_OK, false);
            scenario("continue", 0x90, true);
            putEofScenario();
            recoveryScenario();
            unsolicitedScenario();
        } catch (Throwable failure) {
            failures++;
            System.out.println("FAIL sendheaders-auth uncaught " + failure);
            failure.printStackTrace();
        }
        System.out.println("OBEX-SENDHEADERS-AUTH pass=" + (checks - failures)
                + " fail=" + failures);
        return failures;
    }

    public static void main(String[] args) {
        if (runAll() != 0) {
            System.exit(1);
        }
    }

    private static void scenario(String prefix, int digestCode,
            boolean useData) throws Exception {
        StreamConnection[] pair = Loopback.pair();
        Peer peer = new Peer(prefix, digestCode, pair[1].openInputStream(),
                pair[1].openOutputStream());
        Thread thread = new Thread(peer, "sendheaders-auth-peer-" + prefix);
        thread.start();
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 4096,
                new ObexAuthTestPrimitive());
        client.setAuthenticator(new TestAuthenticator(PASSWORD));
        InputStream input = null;
        DataInputStream data = null;
        Operation operation = null;
        try {
            int connected = client.connect(null).getResponseCode();
            check(prefix + ".connect",
                    connected == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(connected));

            HeaderSet get = client.createHeaderSet();
            get.setHeader(HeaderSet.NAME, "auth-get");
            operation = client.get(get);
            if (useData) {
                data = operation.openDataInputStream();
                input = data;
                expectIOException(prefix + ".raw.already-open",
                        new OpenInput(operation));
            } else {
                input = operation.openInputStream();
                expectIOException(prefix + ".data.already-open",
                        new OpenDataInput(operation));
            }

            HeaderSet challenge = client.createHeaderSet();
            challenge.createAuthenticationChallenge("Phone", false, true);
            boolean rejected = false;
            try {
                operation.sendHeaders(challenge);
            } catch (IOException expected) {
                rejected = true;
            }
            check(prefix + ".sendheaders.rejects-wrong-digest", rejected,
                    "sendHeaders returned without an IOException");
            check(prefix + ".challenge-ended",
                    !client.getAuth().hasChallengeSent(),
                    "failed challenge still outstanding");

            if (useData) {
                expectIOException(prefix + ".data.available",
                        new DataAvailable(data));
                expectIOException(prefix + ".data.read",
                        new DataReader(data));
            } else {
                expectIOException(prefix + ".stream.available",
                        new Available(input));
                expectIOException(prefix + ".stream.read",
                        new Reader(input));
            }
            expectIOException(prefix + ".operation.getResponseCode",
                    new ResponseCode(operation));
            expectIOException(prefix + ".operation.getReceivedHeaders",
                    new ReceivedHeaders(operation));
            expectIOException(prefix + ".operation.openInputStream",
                    new OpenInput(operation));
            expectIOException(prefix + ".operation.sendHeaders",
                    new SendHeaders(operation, client.createHeaderSet()));
            expectIOException(prefix + ".operation.openDataInputStream",
                    new OpenDataInput(operation));

            check(prefix + ".no-wire-before-setpath",
                    peer.postFailurePackets == 0,
                    "packets after failed authentication="
                    + peer.postFailurePackets);
            expectIOException(prefix + ".setpath.rejects-bare-ok",
                    new SetPath(client));
        } finally {
            if (input != null) {
                try {
                    input.close();
                } catch (IOException ignored) {
                }
            }
            if (operation != null) {
                try {
                    operation.close();
                } catch (IOException ignored) {
                }
            }
            client.close();
            if (!await(thread)) {
                check(prefix + ".peer.finished", false,
                        "peer thread still alive");
            }
            if (peer.failure != null) {
                check(prefix + ".peer.failure", false,
                        peer.failure.toString());
            }
            check(prefix + ".setpath-wire", peer.setPathPackets == 1,
                    "setPath packets before closing=" + peer.setPathPackets);
            check(prefix + ".post-failure-wire",
                    peer.postFailurePackets == 1,
                    "packets after failed authentication="
                    + peer.postFailurePackets);
            checks += peer.checks;
            failures += peer.failures;
        }
    }

    private static void putEofScenario() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        TrackingConnection tracked = new TrackingConnection(pair[0]);
        PutEofPeer peer = new PutEofPeer(pair[1],
                pair[1].openInputStream(), pair[1].openOutputStream());
        Thread thread = new Thread(peer, "put-eof-peer");
        thread.start();
        ClientSessionImpl client = new ClientSessionImpl(tracked, 4096);
        Operation operation = null;
        try {
            int connected = client.connect(null).getResponseCode();
            check("put-eof.connect",
                    connected == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(connected));
            HeaderSet put = client.createHeaderSet();
            put.setHeader(HeaderSet.NAME, "put-eof");
            operation = client.put(put);

            HeaderSet more = client.createHeaderSet();
            more.setHeader(HeaderSet.NAME, "more");
            boolean failed = false;
            try {
                operation.sendHeaders(more);
            } catch (IOException expected) {
                failed = true;
            }
            check("put-eof.sendheaders", failed,
                    "sendHeaders returned without an IOException");
            check("put-eof.transport-closed", tracked.closeCalled,
                    "PUT sendHeaders EOF did not close the transport");
        } finally {
            if (operation != null) {
                try {
                    operation.close();
                } catch (IOException ignored) {
                }
            }
            client.close();
            if (!await(thread)) {
                check("put-eof.peer.finished", false,
                        "peer thread still alive");
            }
            if (peer.failure != null) {
                check("put-eof.peer.failure", false, peer.failure.toString());
            }
            checks += peer.checks;
            failures += peer.failures;
        }
    }

    private static void recoveryScenario() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        RecoveryPeer peer = new RecoveryPeer(pair[1].openInputStream(),
                pair[1].openOutputStream());
        Thread thread = new Thread(peer, "recovery-peer");
        thread.start();
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 4096,
                new ObexAuthTestPrimitive());
        client.setAuthenticator(new TestAuthenticator(PASSWORD));
        InputStream input = null;
        Operation operation = null;
        try {
            int connected = client.connect(null).getResponseCode();
            check("recovery.connect",
                    connected == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(connected));
            HeaderSet get = client.createHeaderSet();
            get.setHeader(HeaderSet.NAME, "recovery-get");
            operation = client.get(get);
            input = operation.openInputStream();

            HeaderSet challenge = client.createHeaderSet();
            challenge.createAuthenticationChallenge("Phone", false, true);
            boolean rejected = false;
            try {
                operation.sendHeaders(challenge);
            } catch (IOException expected) {
                rejected = true;
            }
            check("recovery.sendheaders.rejects-wrong-digest", rejected,
                    "sendHeaders returned without an IOException");
            expectIOException("recovery.old.getResponseCode",
                    new ResponseCode(operation));
            expectIOException("recovery.old.getReceivedHeaders",
                    new ReceivedHeaders(operation));
            expectIOException("recovery.old.available",
                    new Available(input));

            HeaderSet path = client.createHeaderSet();
            path.createAuthenticationChallenge("Phone", false, true);
            path.setHeader(HeaderSet.NAME, "recovery-dir");
            HeaderSet pathReply = client.setPath(path, false, true);
            check("recovery.setpath.ok",
                    pathReply.getResponseCode() == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(
                            pathReply.getResponseCode()));
            check("recovery.setpath.challenge-ended",
                    !client.getAuth().hasChallengeSent(),
                    "recovery challenge still outstanding");
            check("recovery.setpath.full-access",
                    !client.getAuth().isReadOnly(),
                    "recovery did not grant full access");

            int delete = client.delete(null).getResponseCode();
            check("recovery.next-operation",
                    delete == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(delete));
        } finally {
            if (input != null) {
                try {
                    input.close();
                } catch (IOException ignored) {
                }
            }
            if (operation != null) {
                try {
                    operation.close();
                } catch (IOException ignored) {
                }
            }
            client.close();
            if (!await(thread)) {
                check("recovery.peer.finished", false,
                        "peer thread still alive");
            }
            if (peer.failure != null) {
                check("recovery.peer.failure", false,
                        peer.failure.toString());
            }
            checks += peer.checks;
            failures += peer.failures;
        }
    }

    private static void unsolicitedScenario() throws Exception {
        StreamConnection[] pair = Loopback.pair();
        UnsolicitedPeer peer = new UnsolicitedPeer(pair[1].openInputStream(),
                pair[1].openOutputStream());
        Thread thread = new Thread(peer, "unsolicited-peer");
        thread.start();
        ClientSessionImpl client = new ClientSessionImpl(pair[0], 4096,
                new ObexAuthTestPrimitive());
        client.setAuthenticator(new TestAuthenticator(PASSWORD));
        try {
            int connected = client.connect(null).getResponseCode();
            check("unsolicited.connect",
                    connected == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(connected));
            HeaderSet path = client.createHeaderSet();
            path.createAuthenticationChallenge("Phone", false, true);
            path.setHeader(HeaderSet.NAME, "auth-dir");
            check("unsolicited.auth.ok",
                    client.setPath(path, false, true).getResponseCode()
                            == ResponseCodes.OBEX_HTTP_OK,
                    "initial challenge did not authenticate");

            boolean challengeBefore = client.getAuth().hasChallengeSent();
            boolean readOnlyBefore = client.getAuth().isReadOnly();
            long idBefore = client.getConnectionID();
            boolean rejected = false;
            try {
                client.get(client.createHeaderSet());
            } catch (IOException expected) {
                rejected = true;
            }
            check("unsolicited.get.rejects", rejected,
                    "unsolicited Auth Response was accepted");
            check("unsolicited.state.challenge",
                    client.getAuth().hasChallengeSent() == challengeBefore,
                    "challenge state changed");
            check("unsolicited.state.readonly",
                    client.getAuth().isReadOnly() == readOnlyBefore,
                    "read-only state changed");
            check("unsolicited.state.connection-id",
                    client.getConnectionID() == idBefore,
                    "connection id changed");
            int delete = -1;
            try {
                delete = client.delete(null).getResponseCode();
            } catch (IOException expected) {
                // The next ordinary operation must not demand authentication.
            }
            check("unsolicited.next-operation",
                    delete == ResponseCodes.OBEX_HTTP_OK,
                    "code=0x" + Integer.toHexString(delete));
        } finally {
            client.close();
            if (!await(thread)) {
                check("unsolicited.peer.finished", false,
                        "peer thread still alive");
            }
            if (peer.failure != null) {
                check("unsolicited.peer.failure", false,
                        peer.failure.toString());
            }
            checks += peer.checks;
            failures += peer.failures;
        }
    }

    private static void expectIOException(String name, Action action) {
        try {
            action.run();
            check(name, false, "returned without an IOException");
        } catch (IOException expected) {
            check(name, true, expected.toString());
        }
    }

    private static final class Peer implements Runnable {
        private final String prefix;
        private final int digestCode;
        private final InputStream input;
        private final OutputStream output;
        volatile Throwable failure;
        volatile int postFailurePackets;
        volatile int setPathPackets;
        int checks;
        int failures;

        Peer(String prefix, int digestCode, InputStream input,
                OutputStream output) {
            this.prefix = prefix;
            this.digestCode = digestCode;
            this.input = input;
            this.output = output;
        }

        public void run() {
            try {
                script();
            } catch (Throwable thrown) {
                failure = thrown;
            }
        }

        private void script() throws IOException {
            expect(0x80, "connect");
            TestWire.writeConnectResponse(output,
                    ResponseCodes.OBEX_HTTP_OK, 255, ID);

            expect(0x03, "get.headers");
            TestWire.writeResponse(output, 0x90);

            expect(0x83, "get.final");
            TestWire.writeResponse(output, 0x90);

            TestWire.Packet challenge = expect(0x83,
                    "get.sendheaders.challenge");
            check("get.sendheaders.challenge-header",
                    challenge.has(TestWire.AUTH_CHALLENGE),
                    "authentication challenge missing");
            TestWire.writeResponse(output, digestCode,
                    TestWire.headerObject(TestWire.AUTH_RESPONSE,
                            wrongResponse()));

            while (true) {
                TestWire.Packet packet = TestWire.readRequest(input);
                if (packet == null) {
                    return;
                }
                postFailurePackets++;
                if (packet.code == 0x85) {
                    setPathPackets++;
                }
                TestWire.writeResponse(output, ResponseCodes.OBEX_HTTP_OK);
            }
        }

        private TestWire.Packet expect(int code, String label)
                throws IOException {
            TestWire.Packet packet = TestWire.readRequest(input);
            if (packet == null) {
                throw new IOException(label + ": peer closed");
            }
            check(label + ".opcode", packet.code == code,
                    "expected 0x" + Integer.toHexString(code) + " got 0x"
                    + Integer.toHexString(packet.code));
            return packet;
        }

        private void check(String name, boolean ok, String detail) {
            checks++;
            if (!ok) {
                failures++;
                System.out.println("FAIL " + prefix + "." + name + " "
                        + detail);
            }
        }
    }

    private static final class PutEofPeer implements Runnable {
        private final StreamConnection connection;
        private final InputStream input;
        private final OutputStream output;
        volatile Throwable failure;
        int checks;
        int failures;

        PutEofPeer(StreamConnection connection, InputStream input,
                OutputStream output) {
            this.connection = connection;
            this.input = input;
            this.output = output;
        }

        public void run() {
            try {
                expect(0x80, "connect");
                TestWire.writeConnectResponse(output,
                        ResponseCodes.OBEX_HTTP_OK, 255, ID);

                expect(0x02, "put.headers");
                TestWire.writeResponse(output, 0x90);

                expect(0x02, "put.sendheaders");
                connection.close();
            } catch (Throwable thrown) {
                failure = thrown;
            }
        }

        private TestWire.Packet expect(int code, String label)
                throws IOException {
            TestWire.Packet packet = TestWire.readRequest(input);
            if (packet == null) {
                throw new IOException(label + ": peer closed");
            }
            check(label + ".opcode", packet.code == code,
                    "expected 0x" + Integer.toHexString(code) + " got 0x"
                    + Integer.toHexString(packet.code));
            return packet;
        }

        private void check(String name, boolean ok, String detail) {
            checks++;
            if (!ok) {
                failures++;
                System.out.println("FAIL " + name + " " + detail);
            }
        }
    }

    private static final class TrackingConnection implements StreamConnection {
        private final StreamConnection delegate;
        volatile boolean closeCalled;

        TrackingConnection(StreamConnection delegate) {
            this.delegate = delegate;
        }

        public InputStream openInputStream() throws IOException {
            return delegate.openInputStream();
        }

        public OutputStream openOutputStream() throws IOException {
            return delegate.openOutputStream();
        }

        public DataInputStream openDataInputStream() throws IOException {
            return delegate.openDataInputStream();
        }

        public java.io.DataOutputStream openDataOutputStream()
                throws IOException {
            return delegate.openDataOutputStream();
        }

        public void close() throws IOException {
            closeCalled = true;
            delegate.close();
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

    private static byte[] challengeNonce(TestWire.Packet packet)
            throws IOException {
        TestWire.Header header = packet.header(TestWire.AUTH_CHALLENGE);
        if (header == null) {
            return null;
        }
        byte[] data = header.value;
        int position = 0;
        while (position + 2 <= data.length) {
            int tag = data[position] & 0xFF;
            int length = data[position + 1] & 0xFF;
            position += 2;
            if (position + length > data.length) {
                return null;
            }
            if (tag == 0x00) {
                if (length != 16) {
                    return null;
                }
                byte[] nonce = new byte[16];
                System.arraycopy(data, position, nonce, 0, 16);
                return nonce;
            }
            position += length;
        }
        return null;
    }

    private static byte[] correctResponse(byte[] nonce) throws IOException {
        byte[] message = new byte[nonce.length + 1 + PASSWORD.length()];
        System.arraycopy(nonce, 0, message, 0, nonce.length);
        message[nonce.length] = (byte) ':';
        for (int i = 0; i < PASSWORD.length(); i++) {
            message[nonce.length + 1 + i] = (byte) PASSWORD.charAt(i);
        }
        return ObexAuth.encodeResponse(ObexAuthTestPrimitive.md5(message),
                null, null);
    }

    private static byte[] wrongResponse() throws IOException {
        return ObexAuth.encodeResponse(new byte[16], null, null);
    }

    private abstract static class Action {
        abstract void run() throws IOException;
    }

    private static final class Reader extends Action {
        private final InputStream input;

        Reader(InputStream input) {
            this.input = input;
        }

        void run() throws IOException {
            input.read();
        }
    }

    private static final class DataReader extends Action {
        private final DataInputStream input;

        DataReader(DataInputStream input) {
            this.input = input;
        }

        void run() throws IOException {
            input.read();
        }
    }

    private static final class Available extends Action {
        private final InputStream input;

        Available(InputStream input) {
            this.input = input;
        }

        void run() throws IOException {
            input.available();
        }
    }

    private static final class DataAvailable extends Action {
        private final DataInputStream input;

        DataAvailable(DataInputStream input) {
            this.input = input;
        }

        void run() throws IOException {
            input.available();
        }
    }

    private static final class ResponseCode extends Action {
        private final Operation operation;

        ResponseCode(Operation operation) {
            this.operation = operation;
        }

        void run() throws IOException {
            operation.getResponseCode();
        }
    }

    private static final class ReceivedHeaders extends Action {
        private final Operation operation;

        ReceivedHeaders(Operation operation) {
            this.operation = operation;
        }

        void run() throws IOException {
            operation.getReceivedHeaders();
        }
    }

    private static final class OpenInput extends Action {
        private final Operation operation;

        OpenInput(Operation operation) {
            this.operation = operation;
        }

        void run() throws IOException {
            operation.openInputStream();
        }
    }

    private static final class OpenDataInput extends Action {
        private final Operation operation;

        OpenDataInput(Operation operation) {
            this.operation = operation;
        }

        void run() throws IOException {
            operation.openDataInputStream();
        }
    }

    private static final class SendHeaders extends Action {
        private final Operation operation;
        private final HeaderSet headers;

        SendHeaders(Operation operation, HeaderSet headers) {
            this.operation = operation;
            this.headers = headers;
        }

        void run() throws IOException {
            operation.sendHeaders(headers);
        }
    }

    private static final class SetPath extends Action {
        private final ClientSessionImpl session;

        SetPath(ClientSessionImpl session) {
            this.session = session;
        }

        void run() throws IOException {
            session.setPath(null, false, true);
        }
    }

    private static final class RecoveryPeer implements Runnable {
        private final InputStream input;
        private final OutputStream output;
        volatile Throwable failure;
        int checks;
        int failures;

        RecoveryPeer(InputStream input, OutputStream output) {
            this.input = input;
            this.output = output;
        }

        public void run() {
            try {
                script();
            } catch (Throwable thrown) {
                failure = thrown;
            }
        }

        private void script() throws IOException {
            expect(0x80, "connect");
            TestWire.writeConnectResponse(output,
                    ResponseCodes.OBEX_HTTP_OK, 255, ID);
            expect(0x03, "get.headers");
            TestWire.writeResponse(output, 0x90);
            expect(0x83, "get.final");
            TestWire.writeResponse(output, 0x90);

            TestWire.Packet challenge = expect(0x83,
                    "get.sendheaders.challenge");
            check("get.sendheaders.challenge-header",
                    challenge.has(TestWire.AUTH_CHALLENGE),
                    "authentication challenge missing");
            TestWire.writeResponse(output, ResponseCodes.OBEX_HTTP_OK,
                    TestWire.headerObject(TestWire.AUTH_RESPONSE,
                            wrongResponse()));

            TestWire.Packet path = readAny("setpath");
            check("setpath.opcode", path.code == 0x85,
                    "expected 0x85 got 0x"
                    + Integer.toHexString(path.code));
            byte[] nonce = challengeNonce(path);
            if (nonce == null) {
                check("setpath.challenge", false,
                        "new authentication challenge missing");
                TestWire.writeResponse(output, ResponseCodes.OBEX_HTTP_OK);
            } else {
                check("setpath.challenge", true, "");
                TestWire.writeResponse(output, ResponseCodes.OBEX_HTTP_OK,
                        TestWire.headerObject(TestWire.AUTH_RESPONSE,
                                correctResponse(nonce)));
            }

            TestWire.Packet ordinary = readAny("ordinary");
            check("ordinary.opcode", ordinary.code == 0x82,
                    "expected 0x82 got 0x"
                    + Integer.toHexString(ordinary.code));
            check("ordinary.no-challenge",
                    !ordinary.has(TestWire.AUTH_CHALLENGE),
                    "ordinary operation carried a challenge");
            TestWire.writeResponse(output, ResponseCodes.OBEX_HTTP_OK);
        }

        private TestWire.Packet expect(int code, String label)
                throws IOException {
            TestWire.Packet packet = readAny(label);
            check(label + ".opcode", packet.code == code,
                    "expected 0x" + Integer.toHexString(code) + " got 0x"
                    + Integer.toHexString(packet.code));
            return packet;
        }

        private TestWire.Packet readAny(String label) throws IOException {
            TestWire.Packet packet = TestWire.readRequest(input);
            if (packet == null) {
                throw new IOException(label + ": peer closed");
            }
            return packet;
        }

        private void check(String name, boolean ok, String detail) {
            checks++;
            if (!ok) {
                failures++;
                System.out.println("FAIL recovery." + name + " " + detail);
            }
        }
    }

    private static final class UnsolicitedPeer implements Runnable {
        private final InputStream input;
        private final OutputStream output;
        volatile Throwable failure;
        int checks;
        int failures;

        UnsolicitedPeer(InputStream input, OutputStream output) {
            this.input = input;
            this.output = output;
        }

        public void run() {
            try {
                script();
            } catch (Throwable thrown) {
                failure = thrown;
            }
        }

        private void script() throws IOException {
            expect(0x80, "connect");
            TestWire.writeConnectResponse(output,
                    ResponseCodes.OBEX_HTTP_OK, 255, ID);
            TestWire.Packet path = expect(0x85, "auth.setpath");
            byte[] nonce = challengeNonce(path);
            if (nonce == null) {
                check("auth.setpath.challenge", false,
                        "initial authentication challenge missing");
                TestWire.writeResponse(output, ResponseCodes.OBEX_HTTP_OK);
            } else {
                check("auth.setpath.challenge", true, "");
                TestWire.writeResponse(output, ResponseCodes.OBEX_HTTP_OK,
                        TestWire.headerObject(TestWire.AUTH_RESPONSE,
                                correctResponse(nonce)));
            }
            expect(0x03, "unsolicited.get");
            TestWire.writeResponse(output, ResponseCodes.OBEX_HTTP_OK,
                    TestWire.headerObject(TestWire.AUTH_RESPONSE,
                            wrongResponse()));
            TestWire.Packet ordinary = expect(0x82, "ordinary");
            check("ordinary.no-challenge",
                    !ordinary.has(TestWire.AUTH_CHALLENGE),
                    "ordinary operation carried a challenge");
            TestWire.writeResponse(output, ResponseCodes.OBEX_HTTP_OK);
        }

        private TestWire.Packet expect(int code, String label)
                throws IOException {
            TestWire.Packet packet = TestWire.readRequest(input);
            if (packet == null) {
                throw new IOException(label + ": peer closed");
            }
            check(label + ".opcode", packet.code == code,
                    "expected 0x" + Integer.toHexString(code) + " got 0x"
                    + Integer.toHexString(packet.code));
            return packet;
        }

        private void check(String name, boolean ok, String detail) {
            checks++;
            if (!ok) {
                failures++;
                System.out.println("FAIL unsolicited." + name + " " + detail);
            }
        }
    }

    private static final class TestAuthenticator implements Authenticator {
        private final byte[] password;

        TestAuthenticator(String password) {
            this.password = ascii(password);
        }

        public PasswordAuthentication onAuthenticationChallenge(
                String description, boolean isUserIdRequired,
                boolean isFullAccess) {
            return new PasswordAuthentication(null, password);
        }

        public byte[] onAuthenticationResponse(byte[] userName) {
            return password;
        }
    }

    private static byte[] ascii(String value) {
        byte[] out = new byte[value.length()];
        for (int i = 0; i < value.length(); i++) {
            out[i] = (byte) value.charAt(i);
        }
        return out;
    }

    private static void check(String name, boolean ok, String detail) {
        checks++;
        if (!ok) {
            failures++;
            System.out.println("FAIL " + name + " " + detail);
        }
    }
}
