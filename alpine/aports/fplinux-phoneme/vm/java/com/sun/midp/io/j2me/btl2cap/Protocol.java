// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.btl2cap;

import java.io.IOException;
import java.io.InterruptedIOException;
import javax.bluetooth.BluetoothConnectionException;
import javax.bluetooth.BluetoothStateException;
import javax.microedition.io.Connection;
import javax.microedition.io.Connector;
import com.sun.cldc.io.ConnectionBaseInterface;

/**
 * GCF protocol entry for {@code btl2cap:}.
 *
 * <p>The Connector strips the scheme and passes the remainder, including the
 * leading {@code //}.  Client sockets are real classic BR/EDR L2CAP
 * connection-oriented endpoints; server URLs return an
 * L2CAPConnectionNotifier.  The implementation never advertises an RFCOMM
 * service and never falls back to RFCOMM.</p>
 */
public class Protocol implements ConnectionBaseInterface {
    public Protocol() {
    }

    public Connection openPrim(String name, int mode, boolean timeouts)
            throws IOException {
        L2capUrl url = L2capUrl.parse(name);
        if (url.server) {
            if (mode != Connector.READ_WRITE) {
                throw new IllegalArgumentException(
                        "btl2cap server requires READ_WRITE");
            }
            return new L2capNotifier(url);
        }
        return openClient(url, timeouts);
    }

    private static Connection openClient(L2capUrl url, boolean timeouts)
            throws IOException {
        int result = NativeL2cap.connect(url.peer, url.psm, url.security,
                url.authorize, url.master,
                url.hasReceiveMtu() ? url.receiveMtu : 0,
                url.hasTransmitMtu() ? url.transmitMtu : 0,
                url.hasTransmitMtu(), timeouts);
        if (result == NativeL2cap.ERR_NOMEM) {
            throw new OutOfMemoryError("L2CAP connection state");
        }
        if (result <= 0) {
            throw nativeFailure(result);
        }
        boolean transferred = false;
        try {
            int receiveMtu = NativeL2cap.receiveMtu(result);
            int transmitMtu = NativeL2cap.transmitMtu(result);
            String peer = NativeL2cap.peer(result);
            L2capConnectionImpl connection = new L2capConnectionImpl(result,
                    peer, false, receiveMtu, transmitMtu);
            transferred = true;
            return connection;
        } finally {
            if (!transferred) {
                NativeL2cap.close(result);
            }
        }
    }

    static IOException nativeFailure(int result) {
        if (result == NativeL2cap.ERR_CANCELLED) {
            return new InterruptedIOException("L2CAP operation cancelled");
        }
        if (result == NativeL2cap.ERR_SECURITY) {
            return new BluetoothConnectionException(
                    BluetoothConnectionException.SECURITY_BLOCK,
                    "L2CAP link security was not established");
        }
        if (result == NativeL2cap.ERR_TIMEOUT) {
            return new BluetoothConnectionException(
                    BluetoothConnectionException.TIMEOUT,
                    "L2CAP connection timed out");
        }
        if (result == NativeL2cap.ERR_PSM) {
            return new BluetoothConnectionException(
                    BluetoothConnectionException.UNKNOWN_PSM,
                    "no L2CAP service is registered for this PSM");
        }
        if (result == NativeL2cap.ERR_NO_RESOURCES) {
            return new BluetoothConnectionException(
                    BluetoothConnectionException.NO_RESOURCES,
                    "L2CAP connection failed: no resources");
        }
        if (result == NativeL2cap.ERR_UNSUPPORTED
                || result == NativeL2cap.ERR_INVALID
                || result == NativeL2cap.ERR_MTU
                || result == NativeL2cap.ERR_MODE) {
            return new BluetoothConnectionException(
                    BluetoothConnectionException.UNACCEPTABLE_PARAMS,
                    "L2CAP connection parameters are not supported");
        }
        if (result == NativeL2cap.ERR_CLOSED || result == NativeL2cap.ERR_EOF) {
            return new IOException("L2CAP connection closed");
        }
        if (result == NativeL2cap.ERR_RADIO) {
            return new BluetoothStateException("Bluetooth radio is off");
        }
        if (result == NativeL2cap.ERR_IO) {
            return new BluetoothConnectionException(
                    BluetoothConnectionException.FAILED_NOINFO,
                    "L2CAP connection failed");
        }
        return new BluetoothConnectionException(
                BluetoothConnectionException.FAILED_NOINFO,
                "L2CAP operation failed");
    }

    static IOException runtimeFailure(int result) {
        if (result == NativeL2cap.ERR_CANCELLED
                || result == NativeL2cap.ERR_TIMEOUT) {
            return new InterruptedIOException("L2CAP operation interrupted");
        }
        if (result == NativeL2cap.ERR_SECURITY) {
            return new BluetoothConnectionException(
                    BluetoothConnectionException.SECURITY_BLOCK,
                    "L2CAP link security was not established");
        }
        return new IOException("L2CAP operation failed");
    }

    static IOException stateFailure(int code) {
        if (code == -1) {
            return new BluetoothStateException(
                    "local device is not connectable");
        }
        return new IOException("cannot make the local device connectable");
    }
}
