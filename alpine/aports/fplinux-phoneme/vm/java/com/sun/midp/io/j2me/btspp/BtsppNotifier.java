// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.btspp;

import java.io.IOException;
import java.io.InterruptedIOException;
import java.util.Vector;
import javax.bluetooth.BluetoothStateException;
import javax.bluetooth.ServiceRecord;
import javax.bluetooth.ServiceRegistrationException;
import javax.microedition.io.StreamConnection;
import javax.microedition.io.StreamConnectionNotifier;
import org.fplinux.phoneme.bluetooth.Bcc;
import org.fplinux.phoneme.bluetooth.BccService;
import org.fplinux.phoneme.bluetooth.BluetoothPeer;
import org.fplinux.phoneme.bluetooth.LocalService;
import org.fplinux.phoneme.bluetooth.SdpRecordEncoder;
import org.fplinux.phoneme.bluetooth.SdpRecords;

/**
 * Numeric RFCOMM server notifier. The listener owns the real dynamically
 * allocated channel; the SDP record is added on the first acceptAndOpen(),
 * updated with the same handle, and removed on close or owner teardown.
 *
 * <p>With {@code authorize=true} the exact accepted Protocol is pending under
 * the notifier lock before the BCC request starts. A close and a pending add
 * cannot interleave, so a closed notifier never prompts. Registration for
 * handoff happens only after the BCC decision and the final closed check.</p>
 */
final class BtsppNotifier implements StreamConnectionNotifier, LocalService {
    private static int nextOwner;

    private final int listener;
    private final int channel;
    private final String ownerPath;
    private final BtsppServiceRecord record;
    private final boolean publishSpp;
    private final boolean bccGate;
    private final boolean authorize;
    private final BccService service;
    private final Vector pending = new Vector();
    private int handle;
    private boolean published;
    private boolean closed;

    BtsppNotifier(RfcommUrl url) throws IOException {
        this(url, true, true);
    }

    /**
     * A transport-only listener keeps the native listen/channel/accept/close
     * lifecycle without creating or publishing an SPP record. The btgoep
     * bridge uses this form and owns its GOEP record separately.
     */
    BtsppNotifier(RfcommUrl url, boolean publishSpp) throws IOException {
        this(url, publishSpp, publishSpp);
    }

    BtsppNotifier(RfcommUrl url, boolean publishSpp, boolean bccGate)
            throws IOException {
        int listenerId = NativeRfcomm.listen(url.security);
        if (listenerId <= 0) {
            throw Protocol.nativeFailure(listenerId);
        }
        listener = listenerId;
        this.publishSpp = publishSpp;
        this.bccGate = bccGate;
        this.authorize = url.authorize;
        try {
            channel = NativeRfcomm.channel(listener);
            if (channel < 1 || channel > 30) {
                throw new IOException("RFCOMM listener channel");
            }
            ownerPath = nextOwnerPath();
            String address = NativeRfcomm.localAddress();
            service = new BccService(BccService.RFCOMM, url.uuid, url.name,
                    address, channel);
            if (publishSpp) {
                record = new BtsppServiceRecord(url.uuid, url.name, channel,
                        address, url.security);
                record.setOwner(this);
            } else {
                record = null;
            }
        } catch (IOException failure) {
            NativeRfcomm.close(listener);
            throw failure;
        } catch (RuntimeException failure) {
            NativeRfcomm.close(listener);
            throw failure;
        } catch (Error failure) {
            NativeRfcomm.close(listener);
            throw failure;
        }
    }

    private static synchronized String nextOwnerPath() {
        nextOwner++;
        return "/org/fplinux/phoneme/btspp/" + nextOwner;
    }

    private static IOException connectableFailure(int code) {
        if (code == -1) {
            return new BluetoothStateException(
                    "local device is not connectable");
        }
        return new IOException("cannot make the local device connectable");
    }

    int channel() {
        return channel;
    }

    public StreamConnection acceptAndOpen() throws IOException {
        ensurePublished();
        return acceptRaw();
    }

    StreamConnection acceptRaw() throws IOException {
        for (;;) {
            synchronized (this) {
                if (closed) {
                    throw new InterruptedIOException("notifier closed");
                }
            }
            int accepted = NativeRfcomm.accept(listener);
            if (accepted == NativeRfcomm.ERR_NOMEM) {
                throw new OutOfMemoryError("RFCOMM accept state");
            }
            if (accepted <= 0) {
                if (closed) {
                    throw new InterruptedIOException("notifier closed");
                }
                throw Protocol.nativeFailure(accepted);
            }
            Protocol connection = null;
            boolean handedOff = false;
            try {
                connection = new Protocol(accepted);
                if (!bccGate || !authorize) {
                    handoff(connection, publishSpp);
                    handedOff = true;
                    return connection;
                }
                if (!addPendingIfOpen(connection)) {
                    throw new InterruptedIOException("notifier closed");
                }
                int decision;
                try {
                    decision = Bcc.authorizeAccepted(connection, service);
                } finally {
                    removePending(connection);
                }
                if (decision == Bcc.APPROVED) {
                    if (!Bcc.isAuthorized(connection)) {
                        throw new IOException(
                                "Bluetooth link is not authenticated");
                    }
                    handoff(connection, publishSpp);
                    handedOff = true;
                    return connection;
                }
                if (decision == Bcc.DENIED
                        || decision == Bcc.UNAUTHENTICATED) {
                    Bcc.release(connection);
                    connection.discard();
                    connection = null;
                    if (closed) {
                        throw new InterruptedIOException("notifier closed");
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
                    if (connection != null) {
                        Bcc.release(connection);
                        connection.discard();
                    }
                    NativeRfcomm.close(accepted);
                }
            }
        }
    }

    private void handoff(Protocol connection, boolean registerSpp)
            throws IOException {
        synchronized (this) {
            if (closed) {
                throw new InterruptedIOException("notifier closed");
            }
            if (bccGate && registerSpp) {
                connection.registerForHandoff();
            }
            if (bccGate) {
                Bcc.register(connection, service);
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

    private synchronized Vector takePending() {
        Vector copy = new Vector();
        for (int i = 0; i < pending.size(); i++) {
            copy.addElement(pending.elementAt(i));
        }
        pending.removeAllElements();
        return copy;
    }

    private synchronized void ensurePublished() throws IOException {
        if (closed) {
            throw new InterruptedIOException("notifier closed");
        }
        if (record == null) {
            throw new IOException("transport-only RFCOMM listener");
        }
        byte[] encoded = null;
        try {
            record.validateForUpdate();
            if (!published) {
                encoded = record.encodeRecord();
            }
        } catch (IllegalArgumentException failure) {
            throw new ServiceRegistrationException(failure.toString());
        } catch (IOException failure) {
            throw new ServiceRegistrationException(failure.toString());
        }
        int connectable = NativeRfcomm.ensureConnectable();
        if (connectable != 1) {
            throw connectableFailure(connectable);
        }
        if (published) {
            return;
        }
        int value;
        try {
            value = SdpRecords.registerRecordWithClasses(ownerPath, encoded,
                    record.getDeviceServiceClasses());
        } catch (IOException failure) {
            throw new ServiceRegistrationException(failure.toString());
        }
        if (value == 0) {
            throw new ServiceRegistrationException("SDP registration failed");
        }
        handle = value;
        published = true;
        record.setHandle(value);
    }

    public void close() throws IOException {
        Vector waiting;
        synchronized (this) {
            if (closed) {
                return;
            }
            closed = true;
            waiting = takePending();
        }
        for (int i = 0; i < waiting.size(); i++) {
            Bcc.cancel((BluetoothPeer) waiting.elementAt(i));
        }
        NativeRfcomm.close(listener);
        if (published) {
            SdpRecords.remove(ownerPath, handle);
        }
    }

    public synchronized ServiceRecord getServiceRecord() {
        return record;
    }

    public synchronized boolean isServiceClosed() {
        return closed;
    }

    public synchronized void updateServiceRecord(ServiceRecord value)
            throws ServiceRegistrationException {
        if (closed || record == null || value != record) {
            throw new IllegalArgumentException("not a local service record");
        }
        if (!published) {
            return;
        }
        record.validateForUpdate();
        byte[] encoded;
        try {
            encoded = record.encodeRecord();
        } catch (SdpRecordEncoder.RecordTooLargeException failure) {
            throw new ServiceRegistrationException(failure.toString());
        } catch (IOException failure) {
            throw new IllegalArgumentException(failure.toString());
        }
        try {
            SdpRecords.updateRecordWithClasses(ownerPath, handle, encoded,
                    record.getDeviceServiceClasses());
        } catch (IOException failure) {
            throw new ServiceRegistrationException(failure.toString());
        }
    }
}
