// SPDX-License-Identifier: GPL-2.0-only
package javax.bluetooth;

import java.io.IOException;
import javax.microedition.io.Connection;
import org.fplinux.phoneme.bluetooth.Bcc;
import org.fplinux.phoneme.bluetooth.Bluetooth;
import org.fplinux.phoneme.bluetooth.BluetoothAddress;
import org.fplinux.phoneme.bluetooth.BluetoothConnections;
import org.fplinux.phoneme.bluetooth.BluetoothLink;
import org.fplinux.phoneme.bluetooth.BluetoothPeer;
import org.fplinux.phoneme.bluetooth.BluetoothSecurity;
import org.fplinux.phoneme.bluetooth.LinkSecurity;

/**
 * A remote Bluetooth device, identified by its address.
 *
 * <p>Identity for a connected peer comes from the transport-owned
 * {@link BluetoothPeer} marker. Notifiers do not implement it. Link
 * authentication, encryption and service authorization remain separate
 * operations and are never inferred from a successful connection.</p>
 */
public class RemoteDevice {
    private static final long LOCAL_ADDRESS_RETRY_MS = 1000L;
    private static String localAddress;
    private static boolean localAddressChecked;
    private static long localAddressRetryAt;
    private static final Object NAME_LOCK = new Object();
    private final String address;

    /** The address is 12 hexadecimal digits without a prefix. */
    protected RemoteDevice(String address) {
        if (address == null) {
            throw new NullPointerException("Bluetooth address");
        }
        if (address.length() != 12) {
            throw new IllegalArgumentException("Bluetooth address length");
        }
        for (int i = 0; i < 12; i++) {
            char c = address.charAt(i);
            if ((c < '0' || c > '9') && (c < 'A' || c > 'F') && (c < 'a' || c > 'f')) {
                throw new IllegalArgumentException("Bluetooth address digit");
            }
        }
        String normalized = address.toUpperCase();
        String local = localAddress();
        if (local != null && local.equals(normalized)) {
            throw new IllegalArgumentException(
                    "address is the local Bluetooth device");
        }
        this.address = normalized;
    }

    /**
     * Resolves the local BD_ADDR once the adapter inventory is available.
     * A null result is not cached, so a later construction retries after the
     * asynchronous initial inventory has completed. The native lookup is
     * read-only and does not power on the radio.
     */
    private static synchronized String localAddress() {
        if (!localAddressChecked) {
            long now = System.currentTimeMillis();
            if (now < localAddressRetryAt) {
                return localAddress;
            }
            String value = Bluetooth.address0();
            if (value != null) {
                localAddress = value.toUpperCase();
                localAddressChecked = true;
                localAddressRetryAt = 0L;
            } else if (Bluetooth.addressAbsent0()) {
                // The inventory is loaded and confirms there is no adapter.
                localAddressChecked = true;
                localAddressRetryAt = 0L;
            } else {
                // The initial inventory is still pending or timed out; retry
                // later instead of blocking every construction.
                localAddressRetryAt = now + LOCAL_ADDRESS_RETRY_MS;
            }
        }
        return localAddress;
    }

    /** Cache the local BD_ADDR when LocalDevice learns it. */
    static synchronized void setLocalAddress(String address) {
        if (address != null) {
            localAddress = address.toUpperCase();
            localAddressChecked = true;
            localAddressRetryAt = 0L;
        }
    }

    /**
     * Retrieves the device at the other end of a connected {@code btspp},
     * {@code btl2cap} or OBEX over RFCOMM connection.
     *
     * <p>A notifier is not a connection to a remote device and is rejected
     * with {@link IllegalArgumentException}. A closed logical connection is
     * rejected with {@link IOException} even if already-opened streams still
     * keep the native endpoint alive.</p>
     */
    public static RemoteDevice getRemoteDevice(Connection conn)
            throws IOException {
        BluetoothPeer peer = requirePeer(conn);
        if (!peer.isOpen()) {
            throw new IOException("Bluetooth connection is closed");
        }
        return new RemoteDevice(BluetoothAddress.normalize(
                peer.remoteAddress()));
    }

    private static BluetoothPeer requirePeer(Connection conn) {
        if (conn == null) {
            throw new NullPointerException("connection");
        }
        if (!(conn instanceof BluetoothPeer)) {
            throw new IllegalArgumentException("not a Bluetooth connection");
        }
        return (BluetoothPeer) conn;
    }

    private BluetoothPeer peerFor(Connection conn) throws IOException {
        BluetoothPeer peer = requirePeer(conn);
        if (!peer.isOpen()) {
            throw new IOException("Bluetooth connection is closed");
        }
        String remote = BluetoothAddress.normalize(peer.remoteAddress());
        if (!address.equals(remote)) {
            throw new IllegalArgumentException(
                    "connection is to another Bluetooth device");
        }
        return peer;
    }

    public final String getBluetoothAddress() {
        return address;
    }

    public String getFriendlyName(boolean alwaysAsk) throws IOException {
        if (!alwaysAsk) {
            // A cached result is a pure lookup and must not wait behind a
            // live request for another address.
            String cached = Bluetooth.cachedName0(address);
            if (cached != null) {
                return cached;
            }
        }
        // The native bridge owns one resolver operation and its cache.
        synchronized (NAME_LOCK) {
            return Bluetooth.remoteName0(address, alwaysAsk);
        }
    }

    /**
     * True only when BlueZ reports Device1.Trusted for this address. Pairing,
     * an open connection and the ACL security bits do not imply trust. An
     * unavailable BlueZ or unknown device reports false.
     */
    public boolean isTrustedDevice() {
        return LinkSecurity.trustState(address) == LinkSecurity.TRUSTED;
    }

    /**
     * True only when the live ACL to this device currently carries the HCI
     * authenticated bit. A missing ACL, an unreadable state and the security
     * requested by one L2CAP/RFCOMM connection all report false.
     */
    public boolean isAuthenticated() {
        int state = LinkSecurity.linkState(address);
        return state > 0 &&
                (state & LinkSecurity.AUTHENTICATED) != 0;
    }

    /**
     * Reports confirmed encryption for application-owned endpoints, or the
     * address-based ACL state when there are no security-capable endpoints.
     */
    public boolean isEncrypted() {
        BluetoothLink[] links = BluetoothConnections.findLinks(address);
        boolean hasSecurity = false;
        for (int i = 0; i < links.length; i++) {
            if (!(links[i] instanceof BluetoothSecurity)) {
                continue;
            }
            hasSecurity = true;
            try {
                int handle = ((BluetoothSecurity) links[i]).securityHandle();
                if (LinkSecurity.encrypted0(handle) == 1) {
                    return true;
                }
            } catch (IOException closed) {
                // A closed snapshot entry cannot authorize a fallback.
            }
        }
        if (hasSecurity) {
            return false;
        }
        return LinkSecurity.peerEncrypted0(address) == 1;
    }

    /**
     * Client-side connections always report false. A server-side connection
     * reports true only after a BCC decision for that connection.
     */
    public boolean isAuthorized(Connection conn) throws IOException {
        BluetoothPeer peer = peerFor(conn);
        return Bcc.isAuthorized(peer);
    }

    /**
     * Authenticates an open application endpoint. No open connection to this
     * device is an IOException; success requires the exact live ACL's AUTH bit.
     */
    public boolean authenticate() throws IOException {
        BluetoothLink[] links = BluetoothConnections.findLinks(address);
        if (links.length == 0) {
            throw new IOException("no open connection to " + address);
        }
        for (int i = 0; i < links.length; i++) {
            if (hasExact(links[i], BluetoothLink.LINK_AUTH)) {
                return true;
            }
        }
        for (int i = 0; i < links.length; i++) {
            if (!(links[i] instanceof BluetoothSecurity)) {
                continue;
            }
            int state = exactState(links[i]);
            if (state < 0 || (state & BluetoothLink.LINK_PRESENT) == 0) {
                continue;
            }
            int handle;
            try {
                handle = ((BluetoothSecurity) links[i]).securityHandle();
            } catch (IOException closed) {
                continue;
            }
            return LinkSecurity.succeeded(
                    LinkSecurity.authenticate0(handle));
        }
        return false;
    }

    /**
     * A client-side connection is rejected. A server-side connection uses
     * the BCC decision for that endpoint.
     */
    public boolean authorize(Connection conn) throws IOException {
        BluetoothPeer peer = peerFor(conn);
        if (!peer.serverSide()) {
            throw new IllegalArgumentException(
                    "local device is the client, not the server");
        }
        return Bcc.authorize(peer) == Bcc.APPROVED;
    }

    /**
     * Checks the exact live ACL and requests an upgrade when needed.
     */
    public boolean encrypt(Connection conn, boolean on) throws IOException {
        BluetoothPeer peer = peerFor(conn);
        if (!(peer instanceof BluetoothLink)) {
            return false;
        }
        BluetoothLink link = (BluetoothLink) peer;
        int state = exactState(link);
        if (state < 0 || (state & BluetoothLink.LINK_PRESENT) == 0) {
            return false;
        }
        if (on) {
            if (!(link instanceof BluetoothSecurity)) {
                return false;
            }
            int handle = ((BluetoothSecurity) link).securityHandle();
            return LinkSecurity.succeeded(
                    LinkSecurity.encrypt0(handle, true));
        }
        return (state & BluetoothLink.LINK_ENCRYPT) == 0;
    }

    private static boolean hasExact(BluetoothLink link, int bit) {
        int state = exactState(link);
        return state >= 0 && (state & BluetoothLink.LINK_PRESENT) != 0 &&
                (state & bit) != 0;
    }

    private static int exactState(BluetoothLink link) {
        try {
            return link.linkState();
        } catch (IOException unavailable) {
            return BluetoothLink.LINK_UNAVAILABLE;
        }
    }

    /** True for a RemoteDevice with the same Bluetooth address. */
    public boolean equals(Object obj) {
        return obj instanceof RemoteDevice && address.equals(((RemoteDevice) obj).address);
    }

    public int hashCode() {
        return address.hashCode();
    }
}
