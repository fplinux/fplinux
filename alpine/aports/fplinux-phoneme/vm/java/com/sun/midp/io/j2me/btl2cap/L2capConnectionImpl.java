// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.btl2cap;

import java.io.IOException;
import javax.bluetooth.L2CAPConnection;
import org.fplinux.phoneme.bluetooth.Bcc;
import org.fplinux.phoneme.bluetooth.BccEndpoint;
import org.fplinux.phoneme.bluetooth.BccState;
import org.fplinux.phoneme.bluetooth.BluetoothAddress;
import org.fplinux.phoneme.bluetooth.BluetoothConnections;
import org.fplinux.phoneme.bluetooth.BluetoothLink;
import org.fplinux.phoneme.bluetooth.BluetoothSecurity;

/**
 * One connected classic BR/EDR L2CAP endpoint.
 *
 * <p>The native id is the only handle; the descriptor belongs to the product
 * network endpoint table and is never exposed to Java. close() clears the
 * handle before releasing it, so a second close cannot target a later
 * endpoint whose numeric id might otherwise look valid. The peer address is
 * read from the live endpoint and cached for the connection lifetime.</p>
 */
final class L2capConnectionImpl
        implements L2CAPConnection, BluetoothSecurity, BccEndpoint {
    private final Object sendLock = new Object();
    private final Object receiveLock = new Object();
    private final Object closeLock = new Object();
    private final String peerAddress;
    private final boolean serverSide;
    private final int receiveMtu;
    private final int transmitMtu;
    private int handle;
    private boolean closed;
    private boolean registered;
    private final BccState bccState = new BccState();

    L2capConnectionImpl(int handle, String peerAddress, boolean serverSide,
            int receiveMtu, int transmitMtu) throws IOException {
        this(handle, peerAddress, serverSide, receiveMtu, transmitMtu, true);
    }

    L2capConnectionImpl(int handle, String peerAddress, boolean serverSide,
            int receiveMtu, int transmitMtu, boolean register)
            throws IOException {
        this.handle = handle;
        this.peerAddress = BluetoothAddress.normalize(peerAddress);
        this.serverSide = serverSide;
        this.receiveMtu = receiveMtu;
        this.transmitMtu = transmitMtu;
        if (register) {
            registerForHandoff();
        }
    }

    public int getReceiveMTU() throws IOException {
        synchronized (closeLock) {
            checkOpen();
            return receiveMtu;
        }
    }

    public int getTransmitMTU() throws IOException {
        synchronized (closeLock) {
            checkOpen();
            return transmitMtu;
        }
    }

    public void send(byte[] data) throws IOException {
        if (data == null) {
            throw new NullPointerException("data");
        }
        synchronized (sendLock) {
            int id;
            synchronized (closeLock) {
                checkOpen();
                id = handle;
            }
            NativeL2cap.send(id, data, 0, data.length);
        }
    }

    public int receive(byte[] inBuf) throws IOException {
        if (inBuf == null) {
            throw new NullPointerException("inBuf");
        }
        synchronized (receiveLock) {
            int id;
            synchronized (closeLock) {
                checkOpen();
                id = handle;
            }
            int count = NativeL2cap.receive(id, inBuf, 0, inBuf.length);
            if (count < 0) {
                throw new IOException("L2CAP receive failed");
            }
            return count;
        }
    }

    public boolean ready() throws IOException {
        synchronized (closeLock) {
            checkOpen();
            return NativeL2cap.ready(handle);
        }
    }

    public String remoteAddress() {
        return peerAddress;
    }

    public boolean isOpen() {
        synchronized (closeLock) {
            return !closed;
        }
    }

    public boolean serverSide() {
        return serverSide;
    }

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

    public int linkState() throws IOException {
        synchronized (closeLock) {
            checkOpen();
            return NativeL2cap.linkState0(handle);
        }
    }

    public int securityHandle() throws IOException {
        synchronized (closeLock) {
            checkOpen();
            return handle;
        }
    }

    public void close() throws IOException {
        int id;
        boolean wasRegistered;
        synchronized (closeLock) {
            if (closed) {
                return;
            }
            closed = true;
            id = handle;
            handle = 0;
            wasRegistered = registered;
            registered = false;
        }
        try {
            Bcc.release(this);
            if (wasRegistered) {
                BluetoothConnections.unregister(this);
            }
        } finally {
            NativeL2cap.close(id);
        }
    }

    private void checkOpen() throws IOException {
        if (closed || handle == 0) {
            throw new IOException("L2CAP connection closed");
        }
    }
}
