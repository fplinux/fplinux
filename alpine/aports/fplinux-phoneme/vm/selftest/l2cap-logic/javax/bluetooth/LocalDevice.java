// SPDX-License-Identifier: GPL-2.0-only
package javax.bluetooth;

/**
 * Host-test local device identity.
 *
 * <p>Only the identity lookup used while constructing the btl2cap notifier is
 * replaced.  The objective is to exercise the L2CAP overlay's own SDP and
 * lifetime code; the existing LocalDevice record routing is covered by its
 * own product tests.</p>
 */
public class LocalDevice {
    private static final LocalDevice INSTANCE = new LocalDevice();

    private LocalDevice() {
    }

    public static LocalDevice getLocalDevice() {
        return INSTANCE;
    }

    public String getBluetoothAddress() {
        return "001122334455";
    }

    public String getFriendlyName() {
        return "FPLinux test";
    }

    public static boolean isPowerOn() {
        return true;
    }

    public static String getProperty(String property) {
        return null;
    }
}
