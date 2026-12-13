// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.btl2cap;

import java.io.InterruptedIOException;
import javax.bluetooth.BluetoothConnectionException;
import javax.bluetooth.BluetoothStateException;
import javax.microedition.io.Connector;

/**
 * Host contract check for a classic L2CAP client refusal through the real
 * Protocol.openPrim path.  The NativeL2cap replacement scripts the native
 * result; the test checks the public status binding.
 */
public final class L2capRefusalTest {
    private static final String URL = "//001122334455:100F";
    private static final int ERR_IO = -2;
    private static final int ERR_TIMEOUT = -3;
    private static final int ERR_CANCELLED = -4;
    private static final int ERR_PEER = -5;
    private static final int ERR_SECURITY = -6;
    private static final int ERR_PSM = -9;
    private static final int ERR_NOMEM = -14;
    private static final int ERR_RADIO = -16;
    private static final int ERR_NO_RESOURCES = -17;

    private static int checks;
    private static int failures;

    private L2capRefusalTest() {
    }

    public static void main(String[] args) {
        expectOpen(ERR_PSM, BluetoothConnectionException.UNKNOWN_PSM,
                "BAD_PSM maps to UNKNOWN_PSM");
        expectOpen(ERR_SECURITY, BluetoothConnectionException.SECURITY_BLOCK,
                "SEC_BLOCK maps to SECURITY_BLOCK");
        expectOpen(ERR_NO_RESOURCES,
                BluetoothConnectionException.NO_RESOURCES,
                "NO_MEM maps to NO_RESOURCES");
        expectOpen(ERR_PEER, BluetoothConnectionException.FAILED_NOINFO,
                "peer failure maps to FAILED_NOINFO");
        expectOpen(ERR_IO, BluetoothConnectionException.FAILED_NOINFO,
                "unclassified I/O maps to FAILED_NOINFO");
        expectOpen(ERR_TIMEOUT, BluetoothConnectionException.TIMEOUT,
                "timeout maps to TIMEOUT");
        expectCancelled();
        expectRadio();
        expectOutOfMemory();

        check(NativeL2cap.ERR_NO_RESOURCES == -17,
                "test stub constant matches the transport ABI");
        System.out.println("L2CAP-REFUSAL-TESTS pass=" + (checks - failures)
                + " fail=" + failures);
        if (failures != 0) {
            throw new RuntimeException("L2CAP refusal mapping failed");
        }
    }

    private static void expectOpen(int code, int status, String what) {
        NativeL2cap.reset();
        NativeL2cap.connectResult = code;
        try {
            new Protocol().openPrim(URL, Connector.READ_WRITE, false);
            check(false, what);
        } catch (BluetoothConnectionException failure) {
            check(failure.getStatus() == status, what);
        } catch (Throwable failure) {
            check(false, what + ": " + failure);
        }
        check(NativeL2cap.connectCalls == 1, what + ": native connect");
    }

    private static void expectCancelled() {
        NativeL2cap.reset();
        NativeL2cap.connectResult = ERR_CANCELLED;
        try {
            new Protocol().openPrim(URL, Connector.READ_WRITE, false);
            check(false, "cancel is interrupted");
        } catch (InterruptedIOException expected) {
            check(true, "cancel is interrupted");
        } catch (Throwable failure) {
            check(false, "cancel is interrupted: " + failure);
        }
    }

    private static void expectRadio() {
        NativeL2cap.reset();
        NativeL2cap.connectResult = ERR_RADIO;
        try {
            new Protocol().openPrim(URL, Connector.READ_WRITE, false);
            check(false, "radio is state");
        } catch (BluetoothStateException expected) {
            check(true, "radio is state");
        } catch (Throwable failure) {
            check(false, "radio is state: " + failure);
        }
    }

    private static void expectOutOfMemory() {
        NativeL2cap.reset();
        NativeL2cap.connectResult = ERR_NOMEM;
        try {
            new Protocol().openPrim(URL, Connector.READ_WRITE, false);
            check(false, "local NOMEM is OutOfMemoryError");
        } catch (OutOfMemoryError expected) {
            check(true, "local NOMEM is OutOfMemoryError");
        } catch (Throwable failure) {
            check(false, "local NOMEM is OutOfMemoryError: " + failure);
        }
    }

    private static void check(boolean value, String what) {
        checks++;
        if (value) {
            return;
        }
        failures++;
        System.out.println("FAIL: " + what);
    }
}
