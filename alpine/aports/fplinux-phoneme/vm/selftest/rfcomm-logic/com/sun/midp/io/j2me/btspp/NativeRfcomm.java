// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.btspp;

import java.io.IOException;
import java.util.Hashtable;
import java.util.Vector;

/**
 * Host stand-in for the RFCOMM KNI bridge. It models the accepted-child
 * channel hold at the socket-lifetime boundary: a listener close leaves the
 * numeric channel held while any accepted child handle is still open.
 */
final class NativeRfcomm {
    static final int ERR_INVALID = -1;
    static final int ERR_IO = -2;
    static final int ERR_TIMEOUT = -3;
    static final int ERR_CANCELLED = -4;
    static final int ERR_PEER = -5;
    static final int ERR_SECURITY = -6;
    static final int ERR_UNSUPPORTED = -7;
    static final int ERR_CLOSED = -9;
    static final int ERR_CHANNEL = -10;
    static final int ERR_NOMEM = -12;
    static final int ERR_RADIO = -15;

    private static final int MAX_CHANNEL = 30;

    static int nextHandle = 100;
    static int listenCount;
    static int lastListenSecurity = -1;
    static int lastAccepted;
    static int closeCalls;
    static int acceptCalls;
    static int ensureConnectableCalls;
    static int ensureConnectableResult = 1;
    static int readResult;
    static boolean blockPeer;
    static boolean peerEntered;
    static boolean peerRelease;
    static boolean blockStreamClose;
    static int streamCloseEntered;
    static boolean streamCloseReleased;
    static boolean blockClose;
    static int closeEntered;
    static final Object peerBarrier = new Object();
    static final Object streamBarrier = new Object();
    static final Object closeBarrier = new Object();
    static final Vector closedHandles = new Vector();
    static final Vector closeSequence = new Vector();
    static final Hashtable peers = new Hashtable();
    static final Hashtable listenerChannels = new Hashtable();
    static final Hashtable childChannels = new Hashtable();

    private static boolean[] listening = new boolean[MAX_CHANNEL + 1];
    private static int[] held = new int[MAX_CHANNEL + 1];

    private NativeRfcomm() {
    }

    static synchronized void reset() {
        nextHandle = 100;
        listenCount = 0;
        lastListenSecurity = -1;
        lastAccepted = 0;
        closeCalls = 0;
        acceptCalls = 0;
        ensureConnectableCalls = 0;
        ensureConnectableResult = 1;
        readResult = 0;
        blockPeer = false;
        peerEntered = false;
        peerRelease = false;
        blockStreamClose = false;
        streamCloseEntered = 0;
        streamCloseReleased = false;
        blockClose = false;
        closeEntered = 0;
        closedHandles.removeAllElements();
        closeSequence.removeAllElements();
        peers.clear();
        listenerChannels.clear();
        childChannels.clear();
        for (int i = 0; i <= MAX_CHANNEL; i++) {
            listening[i] = false;
            held[i] = 0;
        }
    }

    static synchronized int connect(String address, int channel, int security,
            boolean timeouts) throws IOException {
        int handle = nextHandle++;
        peers.put(new Integer(handle), "AABBCCDDEEFF");
        return handle;
    }

    static synchronized int listen(int security) throws IOException {
        listenCount++;
        lastListenSecurity = security;
        for (int channel = 1; channel <= MAX_CHANNEL; channel++) {
            if (!listening[channel] && held[channel] == 0) {
                int handle = nextHandle++;
                listening[channel] = true;
                listenerChannels.put(new Integer(handle),
                        new Integer(channel));
                return handle;
            }
        }
        return ERR_CHANNEL;
    }

    static String localAddress() throws IOException {
        return "001122334455";
    }

    static int ensureConnectable() throws IOException {
        ensureConnectableCalls++;
        return ensureConnectableResult;
    }

    static synchronized int channel(int handle) throws IOException {
        Integer value = (Integer) listenerChannels.get(new Integer(handle));
        if (value == null) {
            return 0;
        }
        return value.intValue();
    }

    static synchronized int accept(int listener) throws IOException {
        acceptCalls++;
        Integer value = (Integer) listenerChannels.get(new Integer(listener));
        if (value == null) {
            return ERR_CLOSED;
        }
        int channel = value.intValue();
        int handle = nextHandle++;
        peers.put(new Integer(handle), "AABBCCDDEEFF");
        childChannels.put(new Integer(handle), new Integer(channel));
        held[channel]++;
        lastAccepted = handle;
        return handle;
    }

    static String peer(int handle) throws IOException {
        if (blockPeer) {
            synchronized (peerBarrier) {
                peerEntered = true;
                peerBarrier.notifyAll();
                while (!peerRelease) {
                    try {
                        peerBarrier.wait();
                    } catch (InterruptedException ignored) {
                        // The test controls the barrier.
                    }
                }
            }
        }
        String value = (String) peers.get(new Integer(handle));
        if (value == null) {
            throw new IOException("test peer missing");
        }
        return value;
    }

    static synchronized int linkState0(int handle) throws IOException {
        return 0;
    }

    static synchronized int transfer(int handle, byte[] data, int offset,
            int count, boolean write) throws IOException {
        if (write) {
            return count;
        }
        return readResult;
    }

    static synchronized int available(int handle) throws IOException {
        return 0;
    }

    static void closeStream(int handle, boolean output) {
        if (!blockStreamClose) {
            return;
        }
        synchronized (streamBarrier) {
            streamCloseEntered++;
            streamBarrier.notifyAll();
            while (!streamCloseReleased) {
                try {
                    streamBarrier.wait();
                } catch (InterruptedException ignored) {
                    // The test controls the barrier.
                }
            }
        }
    }

    static void close(int handle) {
        if (blockClose && handle != 0) {
            synchronized (closeBarrier) {
                closeEntered++;
                closeBarrier.notifyAll();
                long deadline = System.currentTimeMillis() + 500L;
                while (closeEntered < 2) {
                    long remaining = deadline - System.currentTimeMillis();
                    if (remaining <= 0L) {
                        break;
                    }
                    try {
                        closeBarrier.wait(remaining);
                    } catch (InterruptedException ignored) {
                        // The test controls the barrier.
                    }
                }
            }
        }
        synchronized (NativeRfcomm.class) {
            closeCalls++;
            closeSequence.addElement(new Integer(handle));
            closedHandles.addElement(new Integer(handle));
            peers.remove(new Integer(handle));
            Integer listener = (Integer) listenerChannels.remove(
                    new Integer(handle));
            if (listener != null) {
                listening[listener.intValue()] = false;
                return;
            }
            Integer child = (Integer) childChannels.remove(
                    new Integer(handle));
            if (child != null) {
                held[child.intValue()]--;
            }
        }
    }

    static void releasePeer() {
        synchronized (peerBarrier) {
            peerRelease = true;
            peerBarrier.notifyAll();
        }
    }

    static void releaseStreamClose() {
        synchronized (streamBarrier) {
            streamCloseReleased = true;
            streamBarrier.notifyAll();
        }
    }

    static synchronized int closeCountFor(int handle) {
        int count = 0;
        for (int i = 0; i < closeSequence.size(); i++) {
            if (((Integer) closeSequence.elementAt(i)).intValue() == handle) {
                count++;
            }
        }
        return count;
    }

    static synchronized boolean isClosed(int handle) {
        return closedHandles.contains(new Integer(handle));
    }
}
