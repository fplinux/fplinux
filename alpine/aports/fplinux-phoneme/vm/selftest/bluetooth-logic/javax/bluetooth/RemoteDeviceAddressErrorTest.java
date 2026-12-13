// SPDX-License-Identifier: GPL-2.0-only
package javax.bluetooth;

import org.fplinux.phoneme.bluetooth.Bluetooth;

/** Native address0 OutOfMemoryError is not swallowed by RemoteDevice. */
public final class RemoteDeviceAddressErrorTest {
    private static final class Peer extends RemoteDevice {
        Peer(String address) {
            super(address);
        }
    }

    private RemoteDeviceAddressErrorTest() {
    }

    public static void main(String[] args) {
        Bluetooth.setAddressError(true);
        try {
            new Peer("AABBCCDDEEFF");
            throw new IllegalStateException("address0 OOM was swallowed");
        } catch (OutOfMemoryError expected) {
            if (!"address0".equals(expected.getMessage())) {
                throw new IllegalStateException("unexpected OOM message");
            }
        }
        System.out.println("PM-BT-MR3-ADDRESS-OOM pass=1 fail=0");
    }
}
