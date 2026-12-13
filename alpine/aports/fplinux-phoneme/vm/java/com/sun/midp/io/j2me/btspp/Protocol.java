// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.btspp;

import java.io.IOException;
import java.io.InterruptedIOException;
import javax.bluetooth.BluetoothConnectionException;
import javax.microedition.io.Connection;
import javax.microedition.io.Connector;
import javax.microedition.io.StreamConnection;
import com.sun.midp.io.ConnectionBaseAdapter;
import com.sun.midp.security.Permissions;
import com.sun.midp.security.SecurityToken;
import org.fplinux.phoneme.bluetooth.Bcc;
import org.fplinux.phoneme.bluetooth.BccEndpoint;
import org.fplinux.phoneme.bluetooth.BccState;
import org.fplinux.phoneme.bluetooth.BluetoothAddress;
import org.fplinux.phoneme.bluetooth.BluetoothConnections;
import org.fplinux.phoneme.bluetooth.BluetoothLink;
import org.fplinux.phoneme.bluetooth.BluetoothSecurity;

/**
 * Numeric RFCOMM client connection.
 *
 * <p>The URL, mode and security options are validated before the native
 * transport is opened. The peer address is read from the connected native
 * endpoint, not from the URL. Only the server-side notifier and service
 * registration are absent; this class never publishes an SDP record.</p>
 */
public class Protocol extends ConnectionBaseAdapter
        implements StreamConnection, BluetoothSecurity, BccEndpoint {
    private final Object reader = new Object();
    private final Object writer = new Object();
    private final Object closeLock = new Object();
    private int handle;
    private boolean nativeClosed;
    private String peerAddress;
    private boolean serverSide;
    private boolean registered;
    private final BccState bccState = new BccState();

    public final Connection openPrim(String name, int mode, boolean timeouts)
            throws IOException {
        return open(name, mode, timeouts);
    }

    public final Connection openPrim(SecurityToken token, String name)
            throws IOException {
        token.checkIfPermissionAllowed(Permissions.MIDP);
        return open(name, Connector.READ_WRITE, true);
    }

    private Connection open(String name, int mode, boolean timeouts)
            throws IOException {
        RfcommUrl url = RfcommUrl.parse(name);
        if (url.server) {
            if (mode != Connector.READ_WRITE) {
                throw new IllegalArgumentException(
                        "btspp server requires READ_WRITE");
            }
            return new BtsppNotifier(url);
        }
        initStreamConnection(mode);
        int result = NativeRfcomm.connect(url.peer, url.channel, url.security,
                timeouts);
        if (result == NativeRfcomm.ERR_NOMEM) {
            throw new OutOfMemoryError("RFCOMM connection state");
        }
        if (result <= 0) {
            throw nativeFailure(result);
        }
        boolean adopted = false;
        try {
            String address = BluetoothAddress.normalize(
                    NativeRfcomm.peer(result));
            handle = result;
            peerAddress = address;
            serverSide = false;
            registerForHandoff();
            adopted = true;
            return this;
        } finally {
            if (!adopted) {
                handle = 0;
                NativeRfcomm.close(result);
            }
        }
    }

    public Protocol() {
    }

    /** Accepted RFCOMM connection: the local device is the server. */
    Protocol(int accepted) throws IOException {
        this(accepted, true);
    }

    /**
     * Adopts one connected or accepted native RFCOMM endpoint. The caller
     * closes {@code handle} when this constructor throws.
     */
    Protocol(int handle, boolean serverSide) throws IOException {
        String address = BluetoothAddress.normalize(
                NativeRfcomm.peer(handle));
        initStreamConnection(Connector.READ_WRITE);
        this.handle = handle;
        this.serverSide = serverSide;
        this.peerAddress = address;
    }

    /**
     * Called only when this endpoint is handed to an application-facing
     * btspp object. Internal GOEP transport construction does not call it.
     * The flag is set only after successful registration.
     */
    public BccState bccState() {
        return bccState;
    }

    void registerForHandoff() {
        if (registered) {
            return;
        }
        BluetoothConnections.register(this);
        registered = true;
    }

    /** Internal handoff failure: neutralize finalize before the caller
     * closes the native handle. */
    void discard() {
        synchronized (closeLock) {
            handle = 0;
            nativeClosed = true;
        }
        connectionOpen = false;
        registered = false;
    }

    public final void initStreamConnection(int mode) throws IOException {
        super.initStreamConnection(mode);
        if (mode == Connector.READ) {
            maxOStreams = 0;
        } else if (mode == Connector.WRITE) {
            maxIStreams = 0;
        }
    }

    protected int readBytes(byte[] data, int offset, int count)
            throws IOException {
        synchronized (reader) {
            if (iStreams == 0) {
                throw new IOException("Input stream closed");
            }
            return NativeRfcomm.transfer(handle, data, offset, count, false);
        }
    }

    protected int writeBytes(byte[] data, int offset, int count)
            throws IOException {
        synchronized (writer) {
            if (oStreams == 0) {
                throw new IOException("Output stream closed");
            }
            return NativeRfcomm.transfer(handle, data, offset, count, true);
        }
    }

    public int available() throws IOException {
        /* Like the socket protocol, only the stream lifetime owns this
         * check. BaseInputStream.available() already rejects a closed
         * stream; the logical connection may be closed while streams stay
         * usable. */
        return NativeRfcomm.available(handle);
    }

    public String remoteAddress() throws IOException {
        String value = peerAddress;
        if (value == null) {
            throw new IOException("RFCOMM peer address is unavailable");
        }
        return value;
    }

    public boolean isOpen() {
        return connectionOpen;
    }

    public int linkState() throws IOException {
        if (!connectionOpen || handle == 0) {
            throw new IOException("RFCOMM connection closed");
        }
        return NativeRfcomm.linkState0(handle);
    }

    public int securityHandle() throws IOException {
        if (!connectionOpen || handle == 0) {
            throw new IOException("RFCOMM connection closed");
        }
        return handle;
    }

    public void close() throws IOException {
        synchronized (closeLock) {
            Bcc.release(this);
            if (!registered) {
                super.close();
                return;
            }
            try {
                BluetoothConnections.unregister(this);
            } finally {
                registered = false;
                super.close();
            }
        }
    }

    public boolean serverSide() {
        return serverSide;
    }

    protected void notifyClosedInput() {
        NativeRfcomm.closeStream(handle, false);
    }

    protected void notifyClosedOutput() {
        NativeRfcomm.closeStream(handle, true);
    }

    protected void closeInputStream() throws IOException {
        synchronized (closeLock) {
            if (iStreams > 0) {
                super.closeInputStream();
            }
        }
    }

    protected void closeOutputStream() throws IOException {
        synchronized (closeLock) {
            if (oStreams > 0) {
                super.closeOutputStream();
            }
        }
    }

    protected void disconnect() {
        releaseNativeEndpoint();
    }

    protected void finalize() {
        releaseNativeEndpoint();
    }

    /**
     * Closes the native endpoint exactly once. {@code closeCommon()} can call
     * {@code disconnect()} from two streams that close concurrently; the
     * accepted fd must be closed once, and its kernel channel hold released
     * at that close.
     */
    private void releaseNativeEndpoint() {
        int value;
        boolean wasRegistered;
        synchronized (closeLock) {
            if (nativeClosed) {
                return;
            }
            nativeClosed = true;
            value = handle;
            handle = 0;
            wasRegistered = registered;
            registered = false;
        }
        Bcc.release(this);
        try {
            if (wasRegistered) {
                BluetoothConnections.unregister(this);
            }
        } finally {
            if (value != 0) {
                NativeRfcomm.close(value);
            }
        }
    }

    static IOException nativeFailure(int result) {
        if (result == NativeRfcomm.ERR_CANCELLED) {
            return new InterruptedIOException("RFCOMM operation cancelled");
        }
        if (result == NativeRfcomm.ERR_SECURITY) {
            return new BluetoothConnectionException(
                    BluetoothConnectionException.SECURITY_BLOCK,
                    "RFCOMM link security was not established");
        }
        if (result == NativeRfcomm.ERR_TIMEOUT) {
            return new BluetoothConnectionException(
                    BluetoothConnectionException.TIMEOUT,
                    "RFCOMM connection timed out");
        }
        if (result == NativeRfcomm.ERR_UNSUPPORTED ||
                result == NativeRfcomm.ERR_CHANNEL) {
            return new BluetoothConnectionException(
                    BluetoothConnectionException.UNACCEPTABLE_PARAMS,
                    "RFCOMM connection options are not supported");
        }
        if (result == NativeRfcomm.ERR_CLOSED) {
            return new IOException("RFCOMM connection closed");
        }
        return new BluetoothConnectionException(
                BluetoothConnectionException.FAILED_NOINFO,
                "RFCOMM operation failed");
    }
}
