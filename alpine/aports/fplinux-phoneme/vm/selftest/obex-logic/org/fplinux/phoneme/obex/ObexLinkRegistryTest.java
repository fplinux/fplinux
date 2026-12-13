// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import javax.bluetooth.LocalAddressSeed;
import javax.bluetooth.RemoteDevice;
import javax.microedition.io.Connection;
import javax.microedition.io.StreamConnection;
import javax.microedition.io.StreamConnectionNotifier;
import javax.obex.ServerRequestHandler;
import org.fplinux.phoneme.bluetooth.BluetoothConnections;
import org.fplinux.phoneme.bluetooth.BluetoothLink;
import org.fplinux.phoneme.bluetooth.BluetoothSecurity;
import org.fplinux.phoneme.bluetooth.LinkSecurity;
import fplinux.test.FakeStreamLink;

/**
 * GOEP wrapper lifecycle: the internal transport is not the application peer;
 * the session wrapper is registered only after construction and released at
 * its close.
 */
public final class ObexLinkRegistryTest {
    private static int checks;

    private ObexLinkRegistryTest() {
    }

    public static void main(String[] args) throws Exception {
        LocalAddressSeed.set("001122334455");
        clientWrapperOwnsRegistration();
        encryptedGetterUsesSecuritySnapshot();
        serverConstructorHandoff();
        serverWrapperOwnsRegistration();
        System.out.println("OBEX-LINK-REGISTRY-TESTS pass=" + checks
                + " fail=0");
    }

    private static void clientWrapperOwnsRegistration() throws Exception {
        String address = "C0C0C0C0C0C0";
        FakeStreamLink transport = new FakeStreamLink(address);
        require(BluetoothConnections.findLinks(address).length == 0,
                "internal transport is not an application peer");
        ClientSessionImpl session = new ClientSessionImpl(transport, 0xFFFF);
        require(BluetoothConnections.findLinks(address).length == 1,
                "client wrapper is the registered peer");
        transport.setLinkState(BluetoothLink.LINK_PRESENT |
                BluetoothLink.LINK_AUTH | BluetoothLink.LINK_ENCRYPT);
        try {
            RemoteDevice.getRemoteDevice(session).encrypt(session, true);
            throw new IllegalStateException("missing security handle accepted");
        } catch (IOException expected) {
            checks++;
        }
        session.close();
        require(BluetoothConnections.findLinks(address).length == 0,
                "client wrapper close unregisters");
        require(!transport.isOpen(), "client wrapper closes transport");

        SecureTransport secure = new SecureTransport(address);
        ClientSessionImpl protectedSession = new ClientSessionImpl(secure, 0xFFFF);
        RemoteDevice device = RemoteDevice.getRemoteDevice(protectedSession);
        LinkSecurity.reset();
        secure.setLinkState(BluetoothLink.LINK_PRESENT | BluetoothLink.LINK_AUTH |
                BluetoothLink.LINK_ENCRYPT);
        LinkSecurity.encryptResult = LinkSecurity.RESULT_ALREADY;
        require(device.encrypt(protectedSession, true),
                "protected client succeeds through security bridge");
        require(LinkSecurity.lastEncryptHandle == 77 && LinkSecurity.encryptCalls == 1,
                "protected client uses the exact transport handle");
        secure.setLinkState(BluetoothLink.LINK_PRESENT | BluetoothLink.LINK_AUTH);
        LinkSecurity.encryptResult = LinkSecurity.RESULT_OK;
        require(device.encrypt(protectedSession, true), "client upgrade succeeds");
        require(LinkSecurity.lastEncryptHandle == 77 && LinkSecurity.lastEncryptOn &&
                LinkSecurity.encryptCalls == 2, "upgrade reaches fake native bridge");
        require(((BluetoothSecurity) protectedSession).securityHandle() == 77,
                "client handle is exposed while open");
        protectedSession.close();
        try {
            ((BluetoothSecurity) protectedSession).securityHandle();
            throw new IllegalStateException("closed client handle accepted");
        } catch (IOException expected) {
            checks++;
        }
    }

    private static final class SecureTransport extends FakeStreamLink
            implements BluetoothSecurity {
        private final int handle;
        private boolean failHandle;

        SecureTransport(String address) {
            this(address, 77);
        }

        SecureTransport(String address, int handle) {
            super(address);
            this.handle = handle;
        }

        public int securityHandle() throws IOException {
            if (failHandle) {
                throw new IOException("closed during snapshot");
            }
            return handle;
        }
    }

    private static void encryptedGetterUsesSecuritySnapshot() throws Exception {
        String address = "E0E0E0E0E0E0";
        SecureTransport first = new SecureTransport(address, 77);
        ClientSessionImpl session = new ClientSessionImpl(first, 0xFFFF);
        RemoteDevice device = RemoteDevice.getRemoteDevice(session);
        LinkSecurity.reset();
        LinkSecurity.linkValue = LinkSecurity.ENCRYPTED;
        require(!device.isEncrypted(), "pending exact fd does not use address");
        require(LinkSecurity.linkCalls == 0 && LinkSecurity.encryptedCalls == 1,
                "supported snapshot only queries its fd");
        LinkSecurity.encryptedResult = -1;
        require(!device.isEncrypted(), "unavailable exact fd does not use address");
        require(LinkSecurity.linkCalls == 0, "fd error does not cause fallback");
        LinkSecurity.encryptedResult = 1;
        require(device.isEncrypted(), "positive exact fd is encrypted");
        require(LinkSecurity.encryptCalls == 0, "getter does not request upgrade");
        first.failHandle = true;
        require(!device.isEncrypted(), "closed snapshot entry does not use address");
        require(LinkSecurity.linkCalls == 0, "close does not cause address fallback");
        first.failHandle = false;
        LinkSecurity.encryptedResult = 0;
        SecureTransport second = new SecureTransport(address, 78);
        ClientSessionImpl other = new ClientSessionImpl(second, 0xFFFF);
        LinkSecurity.secondHandle = 78;
        LinkSecurity.secondResult = 1;
        require(device.isEncrypted(), "any confirmed endpoint can succeed");
        other.close();
        session.close();
        LinkSecurity.reset();
        LinkSecurity.linkValue = LinkSecurity.ENCRYPTED;
        LinkSecurity.peerResult = 0;
        require(!device.isEncrypted(), "retained native fd blocks transient ACL");
        require(LinkSecurity.peerCalls == 1 && LinkSecurity.linkCalls == 0,
                "unconfirmed native fd prevents address fallback");
        LinkSecurity.peerResult = 1;
        require(device.isEncrypted(), "confirmed retained native fd succeeds");
        require(LinkSecurity.linkCalls == 0, "confirmed native fd avoids fallback");
        LinkSecurity.reset();
        LinkSecurity.linkValue = LinkSecurity.ENCRYPTED;
        require(device.isEncrypted(), "external ACL uses address query");
        require(LinkSecurity.linkCalls == 1, "external ACL queried once");
        FakeStreamLink plain = new FakeStreamLink(address);
        BluetoothConnections.register(plain);
        LinkSecurity.reset();
        LinkSecurity.linkValue = LinkSecurity.ENCRYPTED;
        require(device.isEncrypted(), "non-security snapshot keeps external query");
        require(LinkSecurity.linkCalls == 1, "non-security link uses address query");
        BluetoothConnections.unregister(plain);
        plain.close();
    }

    private static void serverConstructorHandoff() throws Exception {
        String address = "E0E0E0E0E0E0";
        FakeStreamLink transport = new FakeStreamLink(address);
        require(BluetoothConnections.findLinks(address).length == 0,
                "internal server transport is not an application peer");
        ServerSessionImpl session = new ServerSessionImpl(transport, 0xFFFF,
                new Handler(), null, 1L);
        require(BluetoothConnections.findLinks(address).length == 0,
                "completed constructor has not handed off");
        session.registerForHandoff();
        BluetoothLink[] links = BluetoothConnections.findLinks(address);
        require(links.length == 1 && links[0] == session,
                "explicit handoff registers only the wrapper");
        session.closeBeforeStart();
        require(BluetoothConnections.findLinks(address).length == 0,
                "closeBeforeStart unregisters");
        require(!transport.isOpen(), "closeBeforeStart closes transport");
    }

    private static void serverWrapperOwnsRegistration() throws Exception {
        final String address = "D0D0D0D0D0D0";
        StreamConnection[] pair = Loopback.pair();
        final ServerTransport transport = new ServerTransport(address, pair[1]);
        final SessionNotifierImpl notifier = new SessionNotifierImpl(
                new SingleNotifier(transport), 0xFFFF,
                new ObexAuthTestPrimitive());
        final Connection[] returned = new Connection[1];
        final Throwable[] failure = new Throwable[1];
        Thread accept = new Thread(new Runnable() {
            public void run() {
                try {
                    returned[0] = notifier.acceptAndOpen(new Handler());
                } catch (Throwable thrown) {
                    failure[0] = thrown;
                }
            }
        });
        accept.start();
        synchronized (accept) {
            long deadline = System.currentTimeMillis() + 5000L;
            while (accept.isAlive()) {
                long remaining = deadline - System.currentTimeMillis();
                if (remaining <= 0L) {
                    break;
                }
                accept.wait(remaining);
            }
        }
        require(!accept.isAlive() && failure[0] == null && returned[0] != null,
                "notifier hands off the server wrapper");
        Connection wrapper = returned[0];
        try {
            BluetoothLink[] links = BluetoothConnections.findLinks(address);
            require(links.length == 1 && links[0] == wrapper,
                    "only the returned wrapper is registered");
            require(((BluetoothSecurity) wrapper).securityHandle() == 88,
                    "server handle is exposed while open");
            LinkSecurity.reset();
            LinkSecurity.encryptResult = LinkSecurity.RESULT_OK;
            require(RemoteDevice.getRemoteDevice(wrapper).encrypt(wrapper, true),
                    "accepted GOEP session upgrades encryption");
            require(LinkSecurity.encryptCalls == 1 &&
                    LinkSecurity.lastEncryptHandle == 88 && LinkSecurity.lastEncryptOn,
                    "server upgrade uses accepted transport handle");
            transport.expectClosedWrapper(wrapper);
            wrapper.close();
            try {
                ((BluetoothSecurity) wrapper).securityHandle();
                throw new IllegalStateException("closed server handle accepted");
            } catch (IOException expected) {
                checks++;
            }
            require(BluetoothConnections.findLinks(address).length == 0,
                    "server wrapper close unregisters");
            require(!transport.isOpen(), "server wrapper closes transport");
        } finally {
            transport.expectClosedWrapper(wrapper);
            try {
                wrapper.close();
            } catch (IOException ignored) {
                // Preserve the assertion failure.
            }
            notifier.close();
            pair[0].close();
        }
    }

    private static final class SingleNotifier implements StreamConnectionNotifier {
        private final StreamConnection connection;

        SingleNotifier(StreamConnection connection) {
            this.connection = connection;
        }

        public StreamConnection acceptAndOpen() {
            return connection;
        }

        public void close() {
        }
    }

    private static final class ServerTransport
            implements StreamConnection, BluetoothSecurity {
        private final String address;
        private final StreamConnection connection;
        private boolean open = true;
        private Connection closedWrapper;

        ServerTransport(String address, StreamConnection connection) {
            this.address = address;
            this.connection = connection;
        }

        void expectClosedWrapper(Connection wrapper) {
            closedWrapper = wrapper;
        }

        public InputStream openInputStream() throws IOException {
            return connection.openInputStream();
        }

        public OutputStream openOutputStream() throws IOException {
            return connection.openOutputStream();
        }

        public DataInputStream openDataInputStream() throws IOException {
            return new DataInputStream(openInputStream());
        }

        public DataOutputStream openDataOutputStream() throws IOException {
            return new DataOutputStream(openOutputStream());
        }

        public String remoteAddress() {
            return address;
        }

        public boolean isOpen() {
            return open;
        }

        public boolean serverSide() {
            return true;
        }

        public int linkState() {
            return BluetoothLink.LINK_PRESENT;
        }

        public int securityHandle() {
            return 88;
        }

        public void close() throws IOException {
            if (open && closedWrapper != null) {
                boolean rejected = false;
                try {
                    RemoteDevice.getRemoteDevice(closedWrapper);
                } catch (IOException expected) {
                    rejected = true;
                }
                require(rejected,
                        "closed wrapper is rejected while transport is open");
            }
            open = false;
            connection.close();
        }
    }

    private static void require(boolean condition, String message) {
        if (!condition) {
            throw new IllegalStateException(message);
        }
        checks++;
    }

    private static final class Handler extends ServerRequestHandler {
    }
}
