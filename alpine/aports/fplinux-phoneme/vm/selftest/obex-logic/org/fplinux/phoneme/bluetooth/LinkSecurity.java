// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth;

/**
 * Host stand-in for the native link bridge. The real RemoteDevice and
 * connection registry run above it; only the kernel-facing results are
 * scripted.
 */
public final class LinkSecurity {
    public static final int UNAVAILABLE = -1;
    public static final int NO_LINK = 0;
    public static final int AUTHENTICATED = 1;
    public static final int ENCRYPTED = 2;
    public static final int TRUSTED = 1;
    public static final int NOT_TRUSTED = 0;

    public static final int OPERATION_AUTHENTICATE = 1;
    public static final int OPERATION_ENCRYPT_ON = 2;
    public static final int OPERATION_ENCRYPT_OFF = 3;

    public static final int RESULT_FAILED = 0;
    public static final int RESULT_OK = 1;
    public static final int RESULT_ALREADY = 2;
    public static final int RESULT_REFUSED = 3;
    public static final int RESULT_TIMEOUT = 4;
    public static final int RESULT_CANCELLED = 5;

    public static int trustValue = NOT_TRUSTED;
    public static int linkValue = NO_LINK;
    public static int authenticateResult = RESULT_FAILED;
    public static int encryptResult = RESULT_FAILED;
    public static int encryptedResult;
    public static int secondHandle;
    public static int secondResult;
    public static int encryptedCalls;
    public static int peerResult = -1;
    public static int peerCalls;
    public static String lastTrustAddress;
    public static String lastLinkAddress;
    public static int lastAuthHandle;
    public static int lastEncryptHandle;
    public static boolean lastEncryptOn;
    public static int trustCalls;
    public static int linkCalls;
    public static int authCalls;
    public static int encryptCalls;

    private LinkSecurity() {
    }

    public static int trustState(String address) {
        trustCalls++;
        lastTrustAddress = address;
        return trustValue;
    }

    public static int linkState(String address) {
        linkCalls++;
        lastLinkAddress = address;
        return linkValue;
    }

    public static int authenticate0(int handle) {
        authCalls++;
        lastAuthHandle = handle;
        return authenticateResult;
    }

    public static int encrypt0(int handle, boolean on) {
        encryptCalls++;
        lastEncryptHandle = handle;
        lastEncryptOn = on;
        return encryptResult;
    }

    public static int encrypted0(int handle) {
        encryptedCalls++;
        return handle == secondHandle ? secondResult : encryptedResult;
    }

    public static int peerEncrypted0(String address) {
        peerCalls++;
        if (peerResult >= 0) {
            return peerResult;
        }
        return (linkState(address) & ENCRYPTED) != 0 ? 1 : 0;
    }

    public static boolean succeeded(int result) {
        return result == RESULT_OK || result == RESULT_ALREADY;
    }

    public static void reset() {
        trustValue = NOT_TRUSTED;
        linkValue = NO_LINK;
        authenticateResult = RESULT_FAILED;
        encryptResult = RESULT_FAILED;
        encryptedResult = 0;
        secondHandle = 0;
        secondResult = 0;
        encryptedCalls = 0;
        peerResult = -1;
        peerCalls = 0;
        lastTrustAddress = null;
        lastLinkAddress = null;
        lastAuthHandle = 0;
        lastEncryptHandle = 0;
        lastEncryptOn = false;
        trustCalls = 0;
        linkCalls = 0;
        authCalls = 0;
        encryptCalls = 0;
    }
}
