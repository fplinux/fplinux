// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.btl2cap;

import java.io.IOException;
import java.util.Hashtable;

/**
 * Host-test replacement for the native KNI bridge.
 *
 * <p>The product overlay is compiled against this class and the lifecycle
 * test scripts every native result.  This exercises the Java ownership,
 * MTU, SDU, close and error-mapping contracts without a phone or a
 * Bluetooth controller.</p>
 */
final class NativeL2cap {
    /* Kept identical to the product class so a drift check can compare the
     * Java values with l2cap_transport.h. */
    static final int OK = 0;
    static final int ERR_INVALID = -1;
    static final int ERR_IO = -2;
    static final int ERR_TIMEOUT = -3;
    static final int ERR_CANCELLED = -4;
    static final int ERR_PEER = -5;
    static final int ERR_SECURITY = -6;
    static final int ERR_UNSUPPORTED = -7;
    static final int ERR_CLOSED = -8;
    static final int ERR_PSM = -9;
    static final int ERR_AGAIN = -10;
    static final int ERR_PENDING = -11;
    static final int ERR_MTU = -12;
    static final int ERR_MODE = -13;
    static final int ERR_NOMEM = -14;
    static final int ERR_EOF = -15;
    static final int ERR_RADIO = -16;
    static final int ERR_NO_RESOURCES = -17;

    static int connectResult;
    static int listenResult;
    static int acceptResult;
    static int psmResult = 0x1003;
    static int receiveMtuResult = 672;
    static int transmitMtuResult = 672;
    static int sendResult = 1;
    static int receiveResult = 1;
    static boolean readyResult;
    static int ensureConnectableResult = 1;

    static Throwable connectError;
    static Throwable listenError;
    static Throwable acceptError;
    static Throwable receiveMtuError;
    static Throwable transmitMtuError;
    static Throwable sendError;
    static Throwable receiveError;
    static Throwable readyError;

    static int connectCalls;
    static String lastPeer;
    static int lastPsm = -1;
    static int lastSecurity = -1;
    static boolean lastAuthorize;
    static boolean lastMaster;
    static int lastReceiveMtu = -1;
    static int lastTransmitMtu = -1;
    static boolean lastTransmitSet;
    static boolean lastTimeouts;

    static int listenCalls;
    static int lastListenPsm = -1;
    static int lastListenSecurity = -1;
    static boolean lastListenAuthorize;
    static boolean lastListenMaster;
    static int lastListenReceiveMtu = -1;
    static int lastListenTransmitMtu = -1;
    static boolean lastListenTransmitSet;

    static int acceptCalls;
    static int lastAcceptListener = -1;
    static int psmCalls;
    static int lastPsmId = -1;
    static int receiveMtuCalls;
    static int lastReceiveMtuId = -1;
    static int transmitMtuCalls;
    static int lastTransmitMtuId = -1;
    static int closeCalls;
    static int closeCount;
    static int lastCloseId = -1;
    static int ensureConnectableCalls;
    static int nextHandle = 200;
    static String nextPeer = "001122334455";
    static String peerValue = "001122334455";
    static boolean peerFailure;
    static Throwable peerError;
    static int peerCalls;
    static int lastPeerLookupId = -1;

    private static final Hashtable peers = new Hashtable();

    static int sendCalls;
    static int lastSendId = -1;
    static int lastSendOffset = -1;
    static int lastSendLength = -1;
    static String lastSendText;
    static int receiveCalls;
    static int lastReceiveId = -1;
    static int lastReceiveOffset = -1;
    static int lastReceiveLength = -1;
    static byte[] receivePayload;
    static int readyCalls;
    static int lastReadyId = -1;

    static boolean holdReceive;
    static boolean receiveActive;
    static Throwable afterHoldError;

    private NativeL2cap() {
    }

    static synchronized void reset() {
        connectResult = 0;
        listenResult = 0;
        acceptResult = 0;
        psmResult = 0x1003;
        receiveMtuResult = 672;
        transmitMtuResult = 672;
        sendResult = 1;
        receiveResult = 1;
        readyResult = false;
        ensureConnectableResult = 1;
        connectError = null;
        listenError = null;
        acceptError = null;
        receiveMtuError = null;
        transmitMtuError = null;
        sendError = null;
        receiveError = null;
        readyError = null;
        connectCalls = 0;
        lastPeer = null;
        lastPsm = -1;
        lastSecurity = -1;
        lastAuthorize = false;
        lastMaster = false;
        lastReceiveMtu = -1;
        lastTransmitMtu = -1;
        lastTransmitSet = false;
        lastTimeouts = false;
        listenCalls = 0;
        lastListenPsm = -1;
        lastListenSecurity = -1;
        lastListenAuthorize = false;
        lastListenMaster = false;
        lastListenReceiveMtu = -1;
        lastListenTransmitMtu = -1;
        lastListenTransmitSet = false;
        acceptCalls = 0;
        lastAcceptListener = -1;
        psmCalls = 0;
        lastPsmId = -1;
        receiveMtuCalls = 0;
        lastReceiveMtuId = -1;
        transmitMtuCalls = 0;
        lastTransmitMtuId = -1;
        closeCalls = 0;
        closeCount = 0;
        lastCloseId = -1;
        ensureConnectableCalls = 0;
        nextHandle = 200;
        nextPeer = "001122334455";
        peerValue = "001122334455";
        peerFailure = false;
        peerError = null;
        peerCalls = 0;
        lastPeerLookupId = -1;
        peers.clear();
        sendCalls = 0;
        lastSendId = -1;
        lastSendOffset = -1;
        lastSendLength = -1;
        lastSendText = null;
        receiveCalls = 0;
        lastReceiveId = -1;
        lastReceiveOffset = -1;
        lastReceiveLength = -1;
        receivePayload = null;
        readyCalls = 0;
        lastReadyId = -1;
        holdReceive = false;
        receiveActive = false;
        afterHoldError = null;
    }

    static int connect(String peer, int psm, int security,
                       boolean authorize, boolean master,
                       int receiveMtu, int transmitMtu,
                       boolean transmitSet, boolean timeouts)
            throws IOException {
        connectCalls++;
        lastPeer = peer;
        lastPsm = psm;
        lastSecurity = security;
        lastAuthorize = authorize;
        lastMaster = master;
        lastReceiveMtu = receiveMtu;
        lastTransmitMtu = transmitMtu;
        lastTransmitSet = transmitSet;
        lastTimeouts = timeouts;
        throwIf(connectError);
        return connectResult == 0 ? adopt() : connectResult;
    }

    static int listen(int psm, int security, boolean authorize,
                      boolean master, int receiveMtu, int transmitMtu,
                      boolean transmitSet) throws IOException {
        listenCalls++;
        lastListenPsm = psm;
        lastListenSecurity = security;
        lastListenAuthorize = authorize;
        lastListenMaster = master;
        lastListenReceiveMtu = receiveMtu;
        lastListenTransmitMtu = transmitMtu;
        lastListenTransmitSet = transmitSet;
        throwIf(listenError);
        return listenResult == 0 ? adopt() : listenResult;
    }

    static int accept(int listener) throws IOException {
        acceptCalls++;
        lastAcceptListener = listener;
        throwIf(acceptError);
        return acceptResult == 0 ? adopt() : acceptResult;
    }

    static int psm(int listener) throws IOException {
        psmCalls++;
        lastPsmId = listener;
        return psmResult;
    }

    /* Current product connection code queries this; the PSM test does not. */
    static int linkState0(int handle) throws IOException {
        return 0;
    }

    static String peer(int handle) throws IOException {
        peerCalls++;
        lastPeerLookupId = handle;
        if (peerError != null) {
            throwIf(peerError);
        }
        if (peerFailure) {
            throw new IOException("test peer failure");
        }
        String value = (String) peers.get(new Integer(handle));
        return value != null ? value : peerValue;
    }

    static int receiveMtu(int handle) throws IOException {
        receiveMtuCalls++;
        lastReceiveMtuId = handle;
        throwIf(receiveMtuError);
        return receiveMtuResult;
    }

    static int transmitMtu(int handle) throws IOException {
        transmitMtuCalls++;
        lastTransmitMtuId = handle;
        throwIf(transmitMtuError);
        return transmitMtuResult;
    }

    static int send(int handle, byte[] data, int offset, int length)
            throws IOException {
        sendCalls++;
        lastSendId = handle;
        lastSendOffset = offset;
        lastSendLength = length;
        lastSendText = new String(data, offset, length);
        throwIf(sendError);
        return sendResult;
    }

    static int receive(int handle, byte[] data, int offset, int length)
            throws IOException {
        receiveCalls++;
        lastReceiveId = handle;
        lastReceiveOffset = offset;
        lastReceiveLength = length;
        enterReceive();
        if (afterHoldError != null) {
            throwIf(afterHoldError);
        }
        throwIf(receiveError);
        if (receivePayload != null && length > 0) {
            int copy = receivePayload.length < length
                    ? receivePayload.length : length;
            System.arraycopy(receivePayload, 0, data, offset, copy);
        }
        return receiveResult;
    }

    static boolean ready(int handle) throws IOException {
        readyCalls++;
        lastReadyId = handle;
        throwIf(readyError);
        return readyResult;
    }

    static synchronized void close(int handle) {
        closeCalls++;
        closeCount++;
        lastCloseId = handle;
        releaseReceive();
    }

    private static int adopt() {
        int handle = nextHandle++;
        peers.put(new Integer(handle), nextPeer);
        return handle;
    }

    static int ensureConnectable() throws IOException {
        ensureConnectableCalls++;
        return ensureConnectableResult;
    }

    static synchronized void enterReceive() {
        receiveActive = true;
        NativeL2cap.class.notifyAll();
        while (holdReceive) {
            try {
                NativeL2cap.class.wait();
            } catch (InterruptedException expected) {
                // Keep waiting for the test release.
            }
        }
    }

    static synchronized void releaseReceive() {
        holdReceive = false;
        NativeL2cap.class.notifyAll();
    }

    private static void throwIf(Throwable failure) throws IOException {
        if (failure == null) {
            return;
        }
        if (failure instanceof IOException) {
            throw (IOException) failure;
        }
        if (failure instanceof RuntimeException) {
            throw (RuntimeException) failure;
        }
        if (failure instanceof Error) {
            throw (Error) failure;
        }
        throw new IOException(failure.toString());
    }
}
