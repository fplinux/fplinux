// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth;

import java.io.IOException;
import java.lang.ref.WeakReference;

/**
 * Registry of open application-owned Bluetooth endpoints.
 *
 * <p>Notifiers are never registered. Entries are weak so a closed or
 * abandoned object is not kept alive by the registry; explicit logical close
 * unregisters immediately. Lookups also remove cleared and logically closed
 * entries, so streams that remain open after {@code Connection.close()} do
 * not make the connection an open application peer.</p>
 */
public final class BluetoothConnections {
    private static WeakReference[] entries = new WeakReference[8];
    private static int count;

    private BluetoothConnections() {
    }

    /**
     * Adds one endpoint. A growable weak table has no silent capacity drop;
     * an allocation failure propagates to the caller, which still owns the
     * native endpoint and closes it on failure.
     */
    public static synchronized void register(BluetoothPeer connection) {
        if (connection == null) {
            return;
        }
        prune();
        for (int i = 0; i < count; i++) {
            if (entries[i].get() == connection) {
                return;
            }
        }
        if (count == entries.length) {
            WeakReference[] grown = new WeakReference[entries.length * 2];
            System.arraycopy(entries, 0, grown, 0, count);
            entries = grown;
        }
        WeakReference reference = new WeakReference(connection);
        entries[count++] = reference;
    }

    public static synchronized void unregister(BluetoothPeer connection) {
        if (connection == null) {
            return;
        }
        for (int i = 0; i < count; i++) {
            if (entries[i].get() != connection) {
                continue;
            }
            entries[i] = entries[count - 1];
            entries[count - 1] = null;
            count--;
            return;
        }
    }

    /** True when at least one open application connection matches address. */
    public static synchronized boolean hasOpen(String address) {
        prune();
        for (int i = 0; i < count; i++) {
            BluetoothPeer peer = peerAt(i);
            if (peer != null && matches(peer, address)) {
                return true;
            }
        }
        return false;
    }

    /**
     * Every open endpoint to address, including non-L2CAP endpoints. The
     * caller can inspect exact endpoint ACL state before any success.
     */
    public static synchronized BluetoothLink[] findLinks(String address) {
        prune();
        /* One pass with strong locals: a weak reference collected between
         * two passes must not leave a null tail in the returned array. */
        BluetoothLink[] found = new BluetoothLink[count];
        int at = 0;
        for (int i = 0; i < count; i++) {
            BluetoothPeer peer = peerAt(i);
            if (peer instanceof BluetoothLink && matches(peer, address)) {
                found[at++] = (BluetoothLink) peer;
            }
        }
        if (at == found.length) {
            return found;
        }
        BluetoothLink[] exact = new BluetoothLink[at];
        System.arraycopy(found, 0, exact, 0, at);
        return exact;
    }

    private static void prune() {
        int live = 0;

        for (int i = 0; i < count; i++) {
            BluetoothPeer peer = peerAt(i);
            if (peer != null && peer.isOpen()) {
                if (live != i) {
                    entries[live] = entries[i];
                }
                live++;
            }
        }
        for (int i = live; i < count; i++) {
            entries[i] = null;
        }
        count = live;
    }

    private static BluetoothPeer peerAt(int index) {
        return entries[index] == null ? null :
                (BluetoothPeer) entries[index].get();
    }

    private static boolean matches(BluetoothPeer peer, String address) {
        if (!peer.isOpen()) {
            return false;
        }
        try {
            return address.equals(peer.remoteAddress());
        } catch (IOException unavailable) {
            return false;
        }
    }
}
