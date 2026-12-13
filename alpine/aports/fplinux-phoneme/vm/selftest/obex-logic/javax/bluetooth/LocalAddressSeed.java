// SPDX-License-Identifier: GPL-2.0-only
package javax.bluetooth;

/** Test-only seed for the cached local BD_ADDR. */
public final class LocalAddressSeed {
    private LocalAddressSeed() {
    }

    public static void set(String address) {
        RemoteDevice.setLocalAddress(address);
    }
}
