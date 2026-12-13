// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.btspp;

import java.io.IOException;
import java.io.InterruptedIOException;
import javax.bluetooth.BluetoothStateException;
import javax.bluetooth.LocalDevice;
import javax.bluetooth.ServiceRecord;
import javax.bluetooth.ServiceRegistrationException;
import javax.microedition.io.Connection;
import javax.microedition.io.StreamConnection;
import javax.microedition.io.StreamConnectionNotifier;
import javax.obex.Authenticator;
import javax.obex.ServerRequestHandler;
import javax.obex.SessionNotifier;
import org.fplinux.phoneme.bluetooth.BccService;
import org.fplinux.phoneme.bluetooth.LocalService;
import org.fplinux.phoneme.bluetooth.SdpRecords;
import org.fplinux.phoneme.obex.GoepServiceRecord;
import org.fplinux.phoneme.obex.ObexBridge;

/**
 * OBEX server notifier over the existing SPP RFCOMM listener lifecycle.
 *
 * <p>The transport-only {@link BtsppNotifier} owns the native
 * listen/channel/accept/close path. This class adds only the GOEP record,
 * its publication/update/removal and the OBEX session wrapper. The SDP record
 * is registered on the first accept, updated with the same handle and removed
 * on notifier close.</p>
 */
public final class ObexRfcommNotifier implements SessionNotifier, LocalService {
    private static final int LOCAL_MAX = 0xFFFF;
    private static int nextOwner;

    private final BtsppNotifier transport;
    private final int channel;
    private final String ownerPath;
    private final GoepServiceRecord record;
    private final BccService service;
    private final SessionNotifier delegate;
    private int handle;
    private boolean published;
    private boolean transportClosed;

    public ObexRfcommNotifier(RfcommUrl url) throws IOException {
        if (!url.server) {
            throw new IllegalArgumentException("btgoep server URL");
        }
        transport = new BtsppNotifier(url, false, false);
        try {
            channel = transport.channel();
            if (channel < 1 || channel > 30) {
                throw new IOException("RFCOMM listener channel");
            }
            ownerPath = nextOwnerPath();
            String address = LocalDevice.getLocalDevice()
                    .getBluetoothAddress();
            record = new GoepServiceRecord(url.uuid, url.name, channel,
                    address);
            record.setOwner(this);
            service = new BccService(BccService.GOEP, url.uuid, url.name,
                    address, channel);
            delegate = ObexBridge.openNotifier(new Listener(), LOCAL_MAX,
                    service, url.authorize);
        } catch (IOException failure) {
            closeTransportQuietly();
            throw failure;
        } catch (RuntimeException failure) {
            closeTransportQuietly();
            throw failure;
        } catch (Error failure) {
            closeTransportQuietly();
            throw failure;
        }
    }

    private void closeTransportQuietly() {
        try {
            transport.close();
        } catch (Throwable ignored) {
            // Preserve the construction failure.
        }
    }

    private static synchronized String nextOwnerPath() {
        nextOwner++;
        return "/org/fplinux/phoneme/btgoep/" + nextOwner;
    }

    private static IOException connectableFailure(int code) {
        if (code == -1) {
            return new BluetoothStateException(
                    "local device is not connectable");
        }
        return new IOException("cannot make the local device connectable");
    }

    public Connection acceptAndOpen(ServerRequestHandler handler)
            throws IOException {
        if (handler == null) {
            throw new NullPointerException("handler");
        }
        ensurePublished();
        return delegate.acceptAndOpen(handler);
    }

    public Connection acceptAndOpen(ServerRequestHandler handler,
            Authenticator auth) throws IOException {
        if (handler == null) {
            throw new NullPointerException("handler");
        }
        ensurePublished();
        return delegate.acceptAndOpen(handler, auth);
    }

    public void close() throws IOException {
        IOException failure = null;
        try {
            delegate.close();
        } catch (IOException e) {
            failure = e;
        }
        try {
            closeTransport();
        } catch (IOException e) {
            if (failure == null) {
                failure = e;
            }
        }
        if (failure != null) {
            throw failure;
        }
    }

    public synchronized ServiceRecord getServiceRecord() {
        return record;
    }

    public synchronized boolean isServiceClosed() {
        return transportClosed;
    }

    public synchronized void updateServiceRecord(ServiceRecord value)
            throws ServiceRegistrationException {
        if (transportClosed || value != record) {
            throw new IllegalArgumentException("not a local service record");
        }
        if (!published) {
            return;
        }
        byte[] encoded = record.encodeForUpdate();
        try {
            SdpRecords.updateRecordWithClasses(ownerPath, handle, encoded,
                    record.getDeviceServiceClasses());
        } catch (IOException failure) {
            throw new ServiceRegistrationException(failure.toString());
        }
    }

    private synchronized void ensurePublished() throws IOException {
        if (transportClosed) {
            throw new InterruptedIOException("notifier closed");
        }
        byte[] encoded = null;
        if (published) {
            record.validateForRegistration();
        } else {
            encoded = record.encodeForRegistration();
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

    private void closeTransport() throws IOException {
        IOException failure = null;
        synchronized (this) {
            if (!transportClosed) {
                transportClosed = true;
                try {
                    transport.close();
                } catch (IOException e) {
                    failure = e;
                }
            }
        }
        try {
            removePublished();
        } catch (IOException e) {
            if (failure == null) {
                failure = e;
            }
        }
        if (failure != null) {
            throw failure;
        }
    }

    private synchronized void removePublished() throws IOException {
        if (!published) {
            return;
        }
        SdpRecords.remove(ownerPath, handle);
        published = false;
    }

    private final class Listener implements StreamConnectionNotifier {
        public StreamConnection acceptAndOpen() throws IOException {
            return transport.acceptRaw();
        }

        public void close() throws IOException {
            closeTransport();
        }
    }
}
