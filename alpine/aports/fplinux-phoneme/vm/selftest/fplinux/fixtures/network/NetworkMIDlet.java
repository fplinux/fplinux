// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.network;

import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InterruptedIOException;
import javax.microedition.io.Connection;
import javax.microedition.io.ConnectionNotFoundException;
import javax.microedition.io.Connector;
import javax.microedition.io.Datagram;
import javax.microedition.io.HttpConnection;
import javax.microedition.io.HttpsConnection;
import javax.microedition.io.SecureConnection;
import javax.microedition.io.SecurityInfo;
import javax.microedition.io.ServerSocketConnection;
import javax.microedition.io.SocketConnection;
import javax.microedition.io.UDPDatagramConnection;
import javax.microedition.midlet.MIDlet;
import javax.microedition.pki.CertificateException;
import javax.microedition.media.Manager;
import javax.microedition.media.MediaException;
import javax.microedition.media.Player;

public final class NetworkMIDlet extends MIDlet implements Runnable {
    private static final String PAYLOAD_DIGEST =
        "e11360251d1173650cdcd20f111d8f1ca2e412f572e8b36a4dc067121c1799b8";
    private static final int PAYLOAD_BYTES = 32768;

    protected void startApp() {
        new Thread(this).start();
    }

    protected void pauseApp() {}
    protected void destroyApp(boolean unconditional) {}

    public void run() {
        try {
            String testCase = getAppProperty("Test-Case");
            if ("unknown-ca".equals(testCase)) {
                rejectCertificate(getAppProperty("Test-Host"), CertificateException.UNRECOGNIZED_ISSUER);
                return;
            }
            http("http", "Test-HTTP", HttpConnection.GET);
            http("http", "Test-HTTP", HttpConnection.HEAD);
            post();
            tcpEcho();
            tcpListen("127.0.0.1");
            tcpListen("[::1]");
            tcpCancelRead();
            udpEcho();
            udpListen();
            http("https", "Test-HTTPS", HttpConnection.GET);
            mediaLocators();
            tlsEcho();
            rejectCertificate("localhost", CertificateException.SITENAME_MISMATCH);
            System.out.println("PM-NETWORK pass");
        } catch (Throwable e) {
            System.out.println("PM-NETWORK failure: " + e);
            e.printStackTrace();
        } finally {
            notifyDestroyed();
        }
    }

    private String endpoint(String scheme, String property) {
        return scheme + "://" + getAppProperty("Test-Host") + ":" + getAppProperty(property);
    }

    private void mediaLocators() throws Exception {
        String[] schemes = { "http", "https" };
        String[] properties = { "Test-HTTP", "Test-HTTPS" };
        for (int i = 0; i < schemes.length; i++) {
            String base = endpoint(schemes[i], properties[i]);
            String upperBase = schemes[i].toUpperCase() + base.substring(schemes[i].length());
            Player upper = Manager.createPlayer(upperBase + "/mime/wav");
            upper.close();
            Player generic = Manager.createPlayer(base + "/mime/octet");
            generic.close();
            try {
                Manager.createPlayer(base + "/mime/lookalike");
                throw new IOException("Lookalike MIME accepted");
            } catch (MediaException expected) {
            }
            Player player = Manager.createPlayer(base + "/payload");
            check(player.getState() == Player.UNREALIZED, "locator initial state");
            player.close();
            check(player.getState() == Player.CLOSED, "locator close");
            try {
                Manager.createPlayer(base + "/missing");
                throw new IOException("Missing media accepted");
            } catch (IOException expected) {
                check(!"Missing media accepted".equals(expected.getMessage()), "missing status");
            }
            try {
                Manager.createPlayer(base + "/unsupported-media");
                throw new IOException("Unsupported media accepted");
            } catch (MediaException expected) {
            }
            player = Manager.createPlayer(base + "/large-media");
            try {
                player.realize();
                throw new IOException("Oversized media accepted");
            } catch (MediaException expected) {
                check(expected.getMessage().indexOf("too large") >= 0, "media source limit");
            } finally {
                player.close();
            }
            player = Manager.createPlayer(base + "/mime/tone");
            try {
                for (int attempt = 0; attempt < 2; attempt++) {
                    try {
                        player.realize();
                        throw new IOException("Invalid tone locator realized on attempt " + attempt);
                    } catch (MediaException expected) {
                        check(player.getState() == Player.UNREALIZED, "failed tone state");
                        if (attempt == 1) {
                            check("Audio source is closed".equals(expected.getMessage()),
                                  "tone retry error");
                        }
                    }
                }
            } finally {
                player.close();
            }
            cancelMediaRead(base, "/stalled-media", false);
            cancelMediaRead(base, "/stalled-media", true);
            cancelMediaRead(base, "/stalled-chunked-media", false);
            cancelMediaRead(base, "/stalled-chunked-media", true);
        }
        check(contains(Manager.getSupportedContentTypes("file"), "audio/wav"), "file discovery");
        check(!contains(Manager.getSupportedContentTypes("file"), "audio/x-tone-seq"), "file tone discovery");
        String[] protocols = Manager.getSupportedProtocols("audio/wav");
        check(contains(protocols, "file") && contains(protocols, "http") &&
              contains(protocols, "https") && protocols.length == 3, "WAV discovery");
        check(Manager.getSupportedProtocols("audio/unknown").length == 0, "unknown discovery");
        System.out.println("PM-NETWORK media locators");
    }

    private static void cancelMediaRead(String base, String path, boolean close) throws Exception {
        final Player player = Manager.createPlayer(base + path);
        final Object lock = new Object();
        final boolean[] ready = { false };
        final boolean[] finished = { false };
        final Throwable[] result = { null };
        Thread reader = new Thread(new Runnable() {
            public void run() {
                synchronized (lock) {
                    ready[0] = true;
                    lock.notifyAll();
                }
                try {
                    player.realize();
                } catch (Throwable failure) {
                    result[0] = failure;
                } finally {
                    synchronized (lock) {
                        finished[0] = true;
                        lock.notifyAll();
                    }
                }
            }
        });
        reader.start();
        synchronized (lock) {
            while (!ready[0]) {
                lock.wait();
            }
        }
        Thread.sleep(200);
        check(reader.isAlive(), "media reader did not block");
        if (close) {
            player.close();
        } else {
            player.deallocate();
        }
        synchronized (lock) {
            long deadline = System.currentTimeMillis() + 5000;
            long remaining;
            while (!finished[0] && (remaining = deadline - System.currentTimeMillis()) > 0) {
                lock.wait(remaining);
            }
            check(finished[0], "media cancellation did not unblock reader");
        }
        check(result[0] instanceof MediaException, "media cancellation error " + result[0]);
        check(player.getState() == (close ? Player.CLOSED : Player.UNREALIZED),
              "media cancellation state");
        player.close();
    }

    private static boolean contains(String[] values, String expected) {
        for (int i = 0; i < values.length; i++) {
            if (expected.equals(values[i])) {
                return true;
            }
        }
        return false;
    }

    private static void check(boolean condition, String message) throws IOException {
        if (!condition) {
            throw new IOException(message);
        }
    }

    private void http(String scheme, String property, String method) throws IOException {
        String name = endpoint(scheme, property) + "/payload";
        HttpConnection connection = (HttpConnection) Connector.open(name, Connector.READ, true);
        connection.setRequestMethod(method);
        check(connection.getResponseCode() == 200, scheme + " " + method + " status");
        check(connection.getLength() == PAYLOAD_BYTES, scheme + " content-length");
        boolean outputRejected = false;
        try {
            connection.openOutputStream();
        } catch (IOException expected) {
            outputRejected = true;
        }
        check(outputRejected, "HTTP allowed output in READ mode");
        if (connection instanceof HttpsConnection) {
            verifySecurity(((HttpsConnection) connection).getSecurityInfo());
        }
        InputStream input = connection.openInputStream();
        connection.close();
        if (HttpConnection.HEAD.equals(method)) {
            check(input.read() == -1, "HEAD has no body");
        } else {
            verifyPayload(input);
        }
        input.close();
        System.out.println("PM-NETWORK " + scheme + " " + method);
    }

    private void post() throws IOException {
        HttpConnection connection = (HttpConnection) Connector.open(endpoint("http", "Test-HTTP") + "/upload");
        connection.setRequestMethod(HttpConnection.POST);
        connection.setRequestProperty("X-Fixture", "binary-post");
        DataOutputStream output = connection.openDataOutputStream();
        for (int i = 0; i < PAYLOAD_BYTES; i++) {
            output.write(i & 255);
        }
        output.close();
        InputStream input = connection.openInputStream();
        ByteArrayOutputStream response = new ByteArrayOutputStream();
        for (int next = input.read(); next >= 0; next = input.read()) {
            response.write(next);
        }
        check(connection.getResponseCode() == 200, "HTTP POST status");
        check(new String(response.toByteArray()).trim().equals(PAYLOAD_DIGEST), "HTTP POST payload digest");
        input.close();
        connection.close();
        System.out.println("PM-NETWORK http POST");
    }

    private static void verifyPayload(InputStream input) throws IOException {
        byte[] data = new byte[771];
        int received = 0;
        for (int count = input.read(data); count >= 0; count = input.read(data)) {
            for (int i = 0; i < count; i++) {
                check((data[i] & 255) == (received & 255), "Payload byte " + received);
                received++;
            }
        }
        check(received == PAYLOAD_BYTES, "Payload length");
    }

    private void tcpEcho() throws IOException {
        SocketConnection connection = (SocketConnection) Connector.open(endpoint("socket", "Test-TCP"));
        DataInputStream input = connection.openDataInputStream();
        DataOutputStream output = connection.openDataOutputStream();
        connection.setSocketOption(SocketConnection.DELAY, 0);
        check(connection.getSocketOption(SocketConnection.DELAY) == 0, "TCP_NODELAY");
        check(connection.getLocalPort() > 0 && connection.getAddress().length() > 0, "TCP addresses");
        output.writeInt(0x01020304);
        check(input.readInt() == 0x01020304, "TCP echo bytes");
        connection.close();
        output.close();
        input.close();
        System.out.println("PM-NETWORK tcp echo");
    }

    private void tcpListen(String host) throws Exception {
        ServerSocketConnection server = (ServerSocketConnection) Connector.open("socket://");
        int port = server.getLocalPort();
        check(port != 0, "TCP allocated port");
        SocketConnection client = (SocketConnection) Connector.open("socket://" + host + ":" + port);
        SocketConnection accepted = (SocketConnection) server.acceptAndOpen();
        check(accepted.getLocalPort() == port && accepted.getPort() == client.getLocalPort(), "TCP accepted endpoints");
        DataOutputStream writer = client.openDataOutputStream();
        DataInputStream reader = accepted.openDataInputStream();
        writer.writeByte(87);
        writer.close();
        client.close();
        check(reader.readUnsignedByte() == 87, "TCP accepted bytes");
        check(reader.read() == -1, "TCP EOF");
        reader.close();
        accepted.close();
        Thread closing = closeShortly(server);
        try {
            server.acceptAndOpen();
            throw new IOException("TCP accept woke without interruption");
        } catch (InterruptedIOException expected) {
            closing.join();
        }
        System.out.println("PM-NETWORK tcp accept and cancel " + host);
    }

    private void udpEcho() throws IOException {
        UDPDatagramConnection connection = (UDPDatagramConnection) Connector.open(endpoint("datagram", "Test-UDP"));
        Datagram outgoing = connection.newDatagram(new byte[] {0, 9, 8, 7, 0}, 5);
        outgoing.setData(outgoing.getData(), 1, 3);
        connection.send(outgoing);
        byte[] data = new byte[] {99, 99, 99, 99, 99};
        Datagram incoming = connection.newDatagram(data, data.length);
        incoming.setData(data, 1, 2);
        connection.receive(incoming);
        check(incoming.getOffset() == 1 && incoming.getLength() == 2, "UDP truncated packet size");
        check(data[0] == 99 && data[1] == 9 && data[2] == 8 && data[3] == 99, "UDP packet bounds");
        check(incoming.getAddress().endsWith(":" + getAppProperty("Test-UDP")), "UDP sender port");
        connection.send(outgoing);
        incoming.setData(data, 1, 4);
        connection.receive(incoming);
        check(incoming.getLength() == 3 && data[3] == 7, "UDP retains next packet independently");
        connection.close();
        System.out.println("PM-NETWORK udp echo");
    }

    private void tcpCancelRead() throws Exception {
        ServerSocketConnection server = (ServerSocketConnection) Connector.open("socket://");
        String address = "socket://127.0.0.1:" + server.getLocalPort();
        SocketConnection waiting = (SocketConnection) Connector.open(address);
        SocketConnection idlePeer = (SocketConnection) server.acceptAndOpen();
        SocketConnection active = (SocketConnection) Connector.open(address);
        SocketConnection activePeer = (SocketConnection) server.acceptAndOpen();
        final DataInputStream waitingInput = waiting.openDataInputStream();
        final DataOutputStream writer = active.openDataOutputStream();
        final DataInputStream input = activePeer.openDataInputStream();
        final boolean[] transferred = new boolean[1];
        Thread worker = new Thread(new Runnable() {
            public void run() {
                try {
                    Thread.sleep(100);
                    writer.writeInt(451);
                    transferred[0] = input.readInt() == 451;
                } catch (Exception e) {
                    e.printStackTrace();
                } finally {
                    try {
                        waitingInput.close();
                    } catch (IOException e) {
                        e.printStackTrace();
                    }
                }
            }
        });
        worker.start();
        try {
            waitingInput.read();
            throw new IOException("TCP read woke without interruption");
        } catch (InterruptedIOException expected) {
            worker.join();
        }
        check(transferred[0], "Independent TCP readiness");
        waiting.close();
        idlePeer.close();
        writer.close();
        input.close();
        active.close();
        activePeer.close();
        server.close();
        System.out.println("PM-NETWORK independent TCP streams and cancel");
    }

    private void udpListen() throws Exception {
        UDPDatagramConnection listener = (UDPDatagramConnection) Connector.open("datagram://");
        UDPDatagramConnection client = (UDPDatagramConnection) Connector.open("datagram://[::1]:" + listener.getLocalPort());
        Datagram outgoing = client.newDatagram(0);
        client.send(outgoing);
        Datagram incoming = listener.newDatagram(4);
        listener.receive(incoming);
        check(incoming.getLength() == 0 && incoming.getAddress().startsWith("datagram://[::1]:"), "IPv6 zero-length UDP packet");
        Thread closing = closeShortly(listener);
        try {
            listener.receive(incoming);
            throw new IOException("UDP receive woke without interruption");
        } catch (InterruptedIOException expected) {
            closing.join();
        }
        client.close();
        System.out.println("PM-NETWORK udp ipv6 and cancel");
    }

    private static Thread closeShortly(final Connection connection) {
        Thread worker = new Thread(new Runnable() {
            public void run() {
                try {
                    Thread.sleep(100);
                    connection.close();
                } catch (Exception e) {
                    e.printStackTrace();
                }
            }
        });
        worker.start();
        return worker;
    }

    private static void verifySecurity(SecurityInfo session) throws IOException {
        check("TLS".equals(session.getProtocolName()), "TLS protocol name");
        check("3.3".equals(session.getProtocolVersion()) || "3.4".equals(session.getProtocolVersion()), "TLS protocol version");
        check(session.getCipherSuite().length() > 0, "TLS cipher");
        check("X.509".equals(session.getServerCertificate().getType()), "TLS certificate type");
        check(session.getServerCertificate().getNotBefore() <= System.currentTimeMillis()
                && session.getServerCertificate().getNotAfter() >= System.currentTimeMillis(), "TLS certificate time");
    }

    private void tlsEcho() throws IOException {
        SecureConnection connection = (SecureConnection) Connector.open(endpoint("ssl", "Test-TLS"));
        verifySecurity(connection.getSecurityInfo());
        DataOutputStream output = connection.openDataOutputStream();
        DataInputStream input = connection.openDataInputStream();
        output.writeInt(0xffeeddcc);
        check(input.readInt() == 0xffeeddcc, "TLS echo bytes");
        output.close();
        input.close();
        connection.close();
        System.out.println("PM-NETWORK tls echo");
    }

    private void rejectCertificate(String host, byte reason) throws IOException {
        try {
            Connection connection = Connector.open("ssl://" + host + ":" + getAppProperty("Test-TLS"));
            connection.close();
            throw new IOException("TLS accepted unrelated hostname");
        } catch (CertificateException expected) {
            check(expected.getReason() == reason, "Unexpected certificate rejection reason");
            check(expected.getCertificate() != null, "TLS failed certificate");
        }
        System.out.println("PM-NETWORK tls reject certificate " + reason);
    }
}
