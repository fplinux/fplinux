// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.btl2cap;

import java.io.IOException;
import java.io.InterruptedIOException;
import java.util.Vector;
import javax.bluetooth.L2CAPConnection;
import javax.bluetooth.L2CAPConnectionNotifier;
import javax.bluetooth.LocalDevice;
import javax.bluetooth.ServiceRecord;
import javax.bluetooth.ServiceRegistrationException;
import org.fplinux.phoneme.bluetooth.Bcc;
import org.fplinux.phoneme.bluetooth.BccService;
import org.fplinux.phoneme.bluetooth.BluetoothPeer;
import org.fplinux.phoneme.bluetooth.LocalService;
import org.fplinux.phoneme.bluetooth.SdpRecordEncoder;
import org.fplinux.phoneme.bluetooth.SdpRecords;

/**
 * Classic BR/EDR L2CAP server notifier.
 *
 * <p>The listener owns a real kernel-allocated PSM. The local SDP record is
 * added on the first acceptAndOpen() and removed on close or owner teardown.
 * With {@code authorize=true} the accepted endpoint is pending under the
 * notifier lock before the BCC request starts; close and pending add cannot
 * interleave. Registration for handoff is deferred until the BCC decision.</p>
 */
final class L2capNotifier implements L2CAPConnectionNotifier, LocalService {
    private static int nextOwner;

    private final int listener;
    private final int psm;
    private final String uuid;
    private final String ownerPath;
    private final L2capServiceRecord record;
    private final BccService service;
    private final boolean authorize;
    private final Vector pending = new Vector();
    private int handle;
    private boolean published;
    private boolean closed;

    L2capNotifier(L2capUrl url) throws IOException {
        int listenerId = NativeL2cap.listen(0, url.security, url.authorize,
                url.master, url.hasReceiveMtu() ? url.receiveMtu : 0,
                url.hasTransmitMtu() ? url.transmitMtu : 0,
                url.hasTransmitMtu());
        if (listenerId == NativeL2cap.ERR_NOMEM) {
            throw new OutOfMemoryError("L2CAP listener state");
        }
        if (listenerId <= 0) {
            throw Protocol.nativeFailure(listenerId);
        }
        listener = listenerId;
        try {
            psm = NativeL2cap.psm(listener);
            if (psm < 0x1001) {
                throw new IOException("L2CAP listener PSM");
            }
            uuid = url.uuid;
            ownerPath = nextOwnerPath();
            String address =
                    LocalDevice.getLocalDevice().getBluetoothAddress();
            record = new L2capServiceRecord(uuid, url.name, psm, address);
            record.setOwner(this);
            service = new BccService(BccService.L2CAP, uuid, url.name,
                    address, psm);
            authorize = url.authorize;
        } catch (Throwable failure) {
            NativeL2cap.close(listener);
            if (failure instanceof IOException) {
                throw (IOException) failure;
            }
            throw new IOException(failure.toString());
        }
    }

    private static synchronized String nextOwnerPath() {
        nextOwner++;
        return "/org/fplinux/phoneme/btl2cap/" + nextOwner;
    }

    public L2CAPConnection acceptAndOpen() throws IOException {
        ensurePublished();
        return acceptRaw();
    }

    L2CAPConnection acceptRaw() throws IOException {
        for (;;) {
            synchronized (this) {
                if (closed) {
                    throw new InterruptedIOException("notifier closed");
                }
            }
            int accepted = NativeL2cap.accept(listener);
            if (accepted == NativeL2cap.ERR_NOMEM) {
                throw new OutOfMemoryError("L2CAP accept state");
            }
            if (accepted <= 0) {
                if (closed) {
                    throw new InterruptedIOException("notifier closed");
                }
                throw Protocol.runtimeFailure(accepted);
            }
            L2capConnectionImpl connection = null;
            boolean handedOff = false;
            try {
                int receiveMtu = NativeL2cap.receiveMtu(accepted);
                int transmitMtu = NativeL2cap.transmitMtu(accepted);
                String peer = NativeL2cap.peer(accepted);
                connection = new L2capConnectionImpl(accepted, peer, true,
                        receiveMtu, transmitMtu, false);
                if (!authorize) {
                    handoff(connection);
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
                    handoff(connection);
                    handedOff = true;
                    return connection;
                }
                if (decision == Bcc.DENIED
                        || decision == Bcc.UNAUTHENTICATED) {
                    connection.close();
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
                if (!handedOff && connection != null) {
                    connection.close();
                } else if (!handedOff) {
                    NativeL2cap.close(accepted);
                }
            }
        }
    }

    private void handoff(L2capConnectionImpl connection) throws IOException {
        synchronized (this) {
            if (closed) {
                throw new InterruptedIOException("notifier closed");
            }
            connection.registerForHandoff();
            Bcc.register(connection, service);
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
        try {
            record.validateForUpdate();
        } catch (IllegalArgumentException failure) {
            throw new ServiceRegistrationException(failure.toString());
        }
        int connectable = NativeL2cap.ensureConnectable();
        if (connectable != 1) {
            throw Protocol.stateFailure(connectable);
        }
        if (published) {
            return;
        }
        byte[] encoded;
        try {
            encoded = SdpRecordEncoder.encodeAttributes(
                    record.attributeTable(), false);
        } catch (IOException failure) {
            throw new ServiceRegistrationException(failure.toString());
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
        NativeL2cap.close(listener);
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
        if (closed || value != record) {
            throw new IllegalArgumentException("not a local service record");
        }
        if (!published) {
            return;
        }
        record.validateForUpdate();
        byte[] encoded;
        try {
            encoded = SdpRecordEncoder.encodeAttributes(
                    record.attributeTable(), false);
        } catch (IOException failure) {
            throw new ServiceRegistrationException(failure.toString());
        }
        try {
            SdpRecords.updateRecordWithClasses(ownerPath, handle, encoded,
                    record.getDeviceServiceClasses());
        } catch (IOException failure) {
            throw new ServiceRegistrationException(failure.toString());
        }
    }
}
