// SPDX-License-Identifier: GPL-2.0-only
package javax.bluetooth;

import org.fplinux.phoneme.bluetooth.Bluetooth;

/**
 * Confirmed adapter absence is cached, so repeated constructions do not wait
 * for a lookup that cannot succeed.
 */
public final class RemoteDeviceAddressAbsentTest {
    private static final class Peer extends RemoteDevice {
        Peer(String address) {
            super(address);
        }
    }

    private static int checks;

    private RemoteDeviceAddressAbsentTest() {
    }

    public static void main(String[] args) {
        Bluetooth.setAddress(null);
        Bluetooth.setAddressAbsent(true);
        Bluetooth.resetAddressCalls();
        new Peer("A1B2C3D4E5F6");
        require(Bluetooth.addressCalls() == 1, "first absent lookup");
        new Peer("A1B2C3D4E5F6");
        require(Bluetooth.addressCalls() == 1, "absent result cached");
        System.out.println("PM-BT-ADDRESS-ABSENT pass=" + checks + " fail=0");
    }

    private static void require(boolean condition, String message) {
        if (!condition) {
            throw new IllegalStateException(message);
        }
        checks++;
    }
}
