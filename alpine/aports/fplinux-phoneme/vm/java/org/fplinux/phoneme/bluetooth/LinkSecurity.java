// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth;

/**
 * Narrow read-only bridge for the JSR-82 device security queries.
 *
 * <p>Trust comes from BlueZ Device1.Trusted. Authentication and encryption
 * come from the live ACL link mode. Pairing, an open connection, requested
 * transport security and a successful BCC authorization are not
 * substitutions for either fact.</p>
 */
public final class LinkSecurity {
    /** BlueZ or the device is unavailable, or the lookup failed. */
    public static final int UNAVAILABLE = -1;
    /** No ACL, or an ACL with neither exported security bit. */
    public static final int NO_LINK = 0;
    public static final int AUTHENTICATED = 1;
    public static final int ENCRYPTED = 2;
    /** Device1.Trusted is set. */
    public static final int TRUSTED = 1;
    /** Device is known and Device1.Trusted is clear. */
    public static final int NOT_TRUSTED = 0;

    /* Must match fplinux-pm-link.h. */
    public static final int OPERATION_AUTHENTICATE = 1;
    public static final int OPERATION_ENCRYPT_ON = 2;
    public static final int OPERATION_ENCRYPT_OFF = 3;

    public static final int RESULT_FAILED = 0;
    public static final int RESULT_OK = 1;
    public static final int RESULT_ALREADY = 2;
    public static final int RESULT_REFUSED = 3;
    public static final int RESULT_TIMEOUT = 4;
    public static final int RESULT_CANCELLED = 5;
    /** The kernel does not provide the required live-security options. */
    public static final int RESULT_UNSUPPORTED = 6;

    private LinkSecurity() {
    }

    /** Raw BlueZ Device1.Trusted state; never a pairing or ACL result. */
    public static int trustState(String address) {
        return Bluetooth.trusted0(address);
    }

    /** Raw live ACL bits; 0 means no ACL, -1 means the state is unknown. */
    public static int linkState(String address) {
        return Bluetooth.linkState0(address);
    }

    public static native int authenticate0(int handle);

    public static native int encrypt0(int handle, boolean on);

    /** Read-only confirmation for one open endpoint. */
    public static native int encrypted0(int handle);

    /** Confirmed live endpoint or external ACL, after adapter readiness. */
    public static native int peerEncrypted0(String address);

    public static boolean succeeded(int result) {
        return result == RESULT_OK || result == RESULT_ALREADY;
    }
}
