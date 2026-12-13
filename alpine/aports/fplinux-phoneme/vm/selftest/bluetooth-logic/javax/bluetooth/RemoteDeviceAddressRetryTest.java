// SPDX-License-Identifier: GPL-2.0-only
package javax.bluetooth;

import org.fplinux.phoneme.bluetooth.Bluetooth;

/**
 * A transient null lookup is not cached forever; a later construction retries
 * and rejects the real local address, including a lowercase A-F form.
 */
public final class RemoteDeviceAddressRetryTest {
    private static final class Peer extends RemoteDevice {
        Peer(String address) {
            super(address);
        }
    }

    private static int checks;

    private RemoteDeviceAddressRetryTest() {
    }

    public static void main(String[] args) throws Exception {
        Bluetooth.setAddress(null);
        Bluetooth.setAddressAbsent(false);
        Bluetooth.resetAddressCalls();
        new Peer("A1B2C3D4E5F6");
        require(Bluetooth.addressCalls() == 1, "first transient lookup");

        Bluetooth.setAddress("A1B2C3D4E5F6");
        Thread.sleep(1100L);
        try {
            new Peer("a1b2c3d4e5f6");
            throw new IllegalStateException("lowercase local address accepted");
        } catch (IllegalArgumentException expected) {
            checks++;
        }
        require(Bluetooth.addressCalls() == 2, "transient null retried");
        System.out.println("PM-BT-ADDRESS-RETRY pass=" + checks + " fail=0");
    }

    private static void require(boolean condition, String message) {
        if (!condition) {
            throw new IllegalStateException(message);
        }
        checks++;
    }
}
