// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import javax.obex.*;

import java.io.IOException;
import java.io.InterruptedIOException;
import java.util.Vector;
import javax.microedition.io.Connection;
import javax.microedition.io.StreamConnection;
import javax.microedition.io.StreamConnectionNotifier;
import org.fplinux.phoneme.bluetooth.Bcc;
import org.fplinux.phoneme.bluetooth.BccService;
import org.fplinux.phoneme.bluetooth.BluetoothPeer;

/**
 * Concrete private server notifier over one GCF StreamConnectionNotifier.
 *
 * <p>The notifier owns only the listener. An accepted ServerSessionImpl owns
 * its own StreamConnection and survives notifier close. With a BCC service,
 * the public ServerSessionImpl wrapper is authorized before its session
 * thread starts; the internal RFCOMM Protocol is never the application peer.
 * The session is added to the pending set under the notifier lock before the
 * BCC request, so close and add cannot interleave.</p>
 */
final class SessionNotifierImpl implements SessionNotifier {

    private static long nextConnectionId = 1L;

    private final StreamConnectionNotifier notifier;
    private final int localMax;
    private final ObexAuthPrimitive primitive;
    private final BccService bccService;
    private final boolean authorizeBcc;
    private final Vector pending = new Vector();
    private volatile boolean closed;

    SessionNotifierImpl(StreamConnectionNotifier notifier, int localMax) {
        this(notifier, localMax, new ObexAuthNative(), null, false);
    }

    SessionNotifierImpl(StreamConnectionNotifier notifier, int localMax,
            ObexAuthPrimitive primitive) {
        this(notifier, localMax, primitive, null, false);
    }

    SessionNotifierImpl(StreamConnectionNotifier notifier, int localMax,
            ObexAuthPrimitive primitive, BccService bccService,
            boolean authorizeBcc) {
        if (notifier == null) {
            throw new NullPointerException("notifier");
        }
        if (localMax < 255 || localMax > 0xFFFF) {
            throw new IllegalArgumentException("local maximum packet size "
                    + "must be 255..65535");
        }
        this.notifier = notifier;
        this.localMax = localMax;
        this.primitive = primitive;
        this.bccService = bccService;
        this.authorizeBcc = authorizeBcc && bccService != null;
    }

    public Connection acceptAndOpen(ServerRequestHandler handler)
            throws IOException {
        return acceptAndOpen(handler, null);
    }

    public Connection acceptAndOpen(ServerRequestHandler handler,
            Authenticator auth) throws IOException {
        if (handler == null) {
            throw new NullPointerException("handler");
        }
        for (;;) {
            if (closed) {
                throw new InterruptedIOException("OBEX notifier is closed");
            }
            StreamConnection connection;
            try {
                connection = notifier.acceptAndOpen();
            } catch (IOException e) {
                if (closed) {
                    throw new InterruptedIOException(
                            "OBEX notifier is closed");
                }
                throw e;
            }
            if (closed) {
                closeQuietly(connection);
                throw new InterruptedIOException("OBEX notifier is closed");
            }
            long id = nextId();
            ServerSessionImpl session = null;
            boolean handedOff = false;
            try {
                session = new ServerSessionImpl(connection,
                        localMax, handler, auth, id, primitive);
                if (!authorizeBcc) {
                    handoff(session);
                    session.start();
                    handedOff = true;
                    return session;
                }
                BluetoothPeer peer = session;
                if (!addPendingIfOpen(peer)) {
                    throw new InterruptedIOException(
                            "OBEX notifier is closed");
                }
                int decision;
                try {
                    decision = Bcc.authorizeAccepted(peer, bccService);
                } finally {
                    removePending(peer);
                }
                if (decision == Bcc.APPROVED) {
                    if (!Bcc.isAuthorized(peer)) {
                        throw new IOException(
                                "Bluetooth link is not authenticated");
                    }
                    handoff(session);
                    session.start();
                    handedOff = true;
                    return session;
                }
                if (decision == Bcc.DENIED
                        || decision == Bcc.UNAUTHENTICATED) {
                    session.closeBeforeStart();
                    if (closed) {
                        throw new InterruptedIOException(
                                "OBEX notifier is closed");
                    }
                    continue;
                }
                if (decision == Bcc.LINK_UNAVAILABLE) {
                    throw new IOException(
                            "Bluetooth link state is temporarily unavailable");
                }
                if (decision == Bcc.UNAVAILABLE) {
                    throw new IOException(
                            "Bluetooth authorization is unavailable");
                }
                throw new InterruptedIOException(
                        "Bluetooth authorization cancelled");
            } finally {
                if (!handedOff) {
                    if (session != null) {
                        session.closeBeforeStart();
                    } else {
                        closeQuietly(connection);
                    }
                }
            }
        }
    }

    public void close() throws IOException {
        Vector waiting;
        synchronized (this) {
            if (closed) {
                return;
            }
            closed = true;
            waiting = new Vector();
            for (int i = 0; i < pending.size(); i++) {
                waiting.addElement(pending.elementAt(i));
            }
            pending.removeAllElements();
        }
        for (int i = 0; i < waiting.size(); i++) {
            Bcc.cancel((BluetoothPeer) waiting.elementAt(i));
        }
        notifier.close();
    }

    private void handoff(ServerSessionImpl session) throws IOException {
        synchronized (this) {
            if (closed) {
                throw new InterruptedIOException("OBEX notifier is closed");
            }
            session.registerForHandoff();
            if (bccService != null) {
                Bcc.register(session, bccService);
            }
        }
    }

    private synchronized boolean addPendingIfOpen(BluetoothPeer peer) {
        if (closed) {
            return false;
        }
        pending.addElement(peer);
        return true;
    }

    private synchronized void removePending(BluetoothPeer peer) {
        pending.removeElement(peer);
    }

    private static synchronized long nextId() {
        long id = nextConnectionId;
        nextConnectionId++;
        if (nextConnectionId > 0xFFFFFFFFL) {
            nextConnectionId = 1L;
        }
        return id;
    }

    private static void closeQuietly(StreamConnection connection) {
        try {
            connection.close();
        } catch (IOException ignored) {
            // Preserve the accept/construction failure.
        }
    }
}
