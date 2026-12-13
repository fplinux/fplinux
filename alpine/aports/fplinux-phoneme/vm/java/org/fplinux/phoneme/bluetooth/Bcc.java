// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth;

import java.io.IOException;
import java.util.Enumeration;
import java.util.Hashtable;

/**
 * Server-side BCC authorization for accepted Bluetooth connections.
 *
 * <p>Service identity and approval live in the exact endpoint's
 * {@link BccState}; there is no strong global service/decision table. An
 * approval is stored only if the endpoint is still open and not released.
 * All success paths use the endpoint-specific {@link BluetoothLink#linkState}
 * before and after the dialog. An unreadable state is temporary and keeps an
 * existing approval; absent/no AUTH clears it.</p>
 */
public final class Bcc {
    public static final int APPROVED = 1;
    public static final int DENIED = 0;
    public static final int CANCELLED = -1;
    public static final int UNAVAILABLE = -2;
    public static final int UNAUTHENTICATED = -3;
    public static final int LINK_UNAVAILABLE = -4;

    /* Transient in-flight tokens only; cleared in finally. */
    private static final Hashtable pending = new Hashtable();
    private static int nextToken = 1;

    private Bcc() {
    }

    /** Stores the service identity in the exact endpoint after handoff. */
    public static void register(BluetoothPeer peer, BccService service) {
        BccState state = stateOf(peer);
        if (state != null) {
            state.setService(service);
        }
    }

    public static int authorizeAccepted(BluetoothPeer peer, BccService service)
            throws IOException {
        requireServerPeer(peer);
        return decide(peer, service);
    }

    public static int authorize(BluetoothPeer peer) throws IOException {
        requireServerPeer(peer);
        BccState state = stateOf(peer);
        if (state == null) {
            return UNAVAILABLE;
        }
        BccService service = state.service();
        if (service == null) {
            service = new BccService(BccService.UNKNOWN, null, null, null, 0);
        }
        return decide(peer, service);
    }

    public static boolean isAuthorized(BluetoothPeer peer) throws IOException {
        if (peer == null || !peer.serverSide()) {
            return false;
        }
        BccState state = stateOf(peer);
        if (state == null || state.isReleased() ||
                state.decision() != APPROVED) {
            return false;
        }
        if (!peer.isOpen()) {
            state.clearDecision();
            return false;
        }
        int exact = exactState(peer);
        if (exact == BluetoothLink.LINK_UNAVAILABLE) {
            return false;
        }
        if (!authenticated(exact)) {
            state.clearDecision();
            return false;
        }
        return true;
    }

    public static void cancel(BluetoothPeer peer) {
        if (peer == null) {
            return;
        }
        BccState state = stateOf(peer);
        if (state != null) {
            state.cancel();
        }
        Integer token;
        synchronized (pending) {
            token = (Integer) pending.get(peer);
        }
        if (token != null) {
            BccAuthority.cancel(token.intValue());
        }
    }

    /** Releases the endpoint-owned identity and approval. */
    public static void release(BluetoothPeer peer) {
        if (peer == null) {
            return;
        }
        BccState state = stateOf(peer);
        if (state != null) {
            state.release();
        }
        Integer token;
        synchronized (pending) {
            token = (Integer) pending.get(peer);
        }
        if (token != null) {
            BccAuthority.cancel(token.intValue());
        }
    }

    private static int decide(BluetoothPeer peer, BccService service)
            throws IOException {
        BccState state = stateOf(peer);
        if (state == null || state.isReleased()) {
            return UNAVAILABLE;
        }
        String address = BluetoothAddress.normalize(peer.remoteAddress());
        int exact = exactState(peer);
        if (exact == BluetoothLink.LINK_UNAVAILABLE) {
            return LINK_UNAVAILABLE;
        }
        if (!authenticated(exact)) {
            state.clearDecision();
            return UNAUTHENTICATED;
        }
        int previous = state.decision();
        if (previous == APPROVED) {
            return APPROVED;
        }
        if (previous < 0) {
            return DENIED;
        }
        if (state.isCancelled()) {
            return CANCELLED;
        }
        int trust = LinkSecurity.trustState(address);
        if (trust == LinkSecurity.TRUSTED) {
            if (state.isCancelled() || state.isReleased()) {
                return CANCELLED;
            }
            if (!state.approveIfOpen(peer.isOpen())) {
                return CANCELLED;
            }
            return APPROVED;
        }
        int token;
        synchronized (state) {
            if (state.isReleased() || state.isCancelled()) {
                return CANCELLED;
            }
            token = beginPending(peer);
        }
        if (token == 0) {
            return CANCELLED;
        }
        int result;
        try {
            if (service == null) {
                service = new BccService(BccService.UNKNOWN, null, null, null,
                        0);
            }
            result = BccAuthority.request(token, service.transport,
                    service.channel, service.uuid, service.name, address,
                    service.localAddress);
        } finally {
            synchronized (pending) {
                pending.remove(peer);
            }
        }
        if (result == BccAuthority.ALLOW) {
            int after = exactState(peer);
            if (after == BluetoothLink.LINK_UNAVAILABLE) {
                if (state.isCancelled() || state.isReleased()) {
                    return CANCELLED;
                }
                state.approveIfOpen(peer.isOpen());
                return LINK_UNAVAILABLE;
            }
            if (!authenticated(after)) {
                state.clearDecision();
                return UNAUTHENTICATED;
            }
            return state.approveIfOpen(peer.isOpen()) ? APPROVED :
                    CANCELLED;
        }
        if (result == BccAuthority.DENY) {
            if (state.isCancelled()) {
                return CANCELLED;
            }
            state.denyIfOpen(peer.isOpen());
            return DENIED;
        }
        if (result == BccAuthority.CANCELLED) {
            return CANCELLED;
        }
        return UNAVAILABLE;
    }

    private static BccState stateOf(BluetoothPeer peer) {
        return peer instanceof BccEndpoint ?
                ((BccEndpoint) peer).bccState() : null;
    }

    private static void requireServerPeer(BluetoothPeer peer)
            throws IOException {
        if (peer == null) {
            throw new NullPointerException("peer");
        }
        if (!peer.serverSide()) {
            throw new IllegalArgumentException(
                    "local device is the client, not the server");
        }
        if (!peer.isOpen()) {
            throw new IOException("Bluetooth connection is closed");
        }
    }

    private static int exactState(BluetoothPeer peer) {
        if (!(peer instanceof BluetoothLink)) {
            return BluetoothLink.LINK_UNAVAILABLE;
        }
        try {
            return ((BluetoothLink) peer).linkState();
        } catch (IOException unavailable) {
            return BluetoothLink.LINK_UNAVAILABLE;
        }
    }

    private static boolean authenticated(int state) {
        return state >= 0 &&
                (state & BluetoothLink.LINK_PRESENT) != 0 &&
                (state & BluetoothLink.LINK_AUTH) != 0;
    }

    private static int beginPending(BluetoothPeer peer) {
        synchronized (pending) {
            if (pending.get(peer) != null) {
                return 0;
            }
            int token = nextToken;
            nextToken++;
            if (nextToken <= 0) {
                nextToken = 1;
            }
            while (tokenInFlight(token)) {
                token = nextToken;
                nextToken++;
                if (nextToken <= 0) {
                    nextToken = 1;
                }
            }
            pending.put(peer, new Integer(token));
            return token;
        }
    }

    private static boolean tokenInFlight(int token) {
        for (Enumeration values = pending.elements();
                values.hasMoreElements();) {
            if (((Integer) values.nextElement()).intValue() == token) {
                return true;
            }
        }
        return false;
    }
}
