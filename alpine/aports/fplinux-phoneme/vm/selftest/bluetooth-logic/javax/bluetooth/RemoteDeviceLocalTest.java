// SPDX-License-Identifier: GPL-2.0-only
package javax.bluetooth;

import org.fplinux.phoneme.bluetooth.Bluetooth;

/** MR3 local-address rejection and non-local miss address. */
public final class RemoteDeviceLocalTest {
    private static int checks;

    private static final class Peer extends RemoteDevice {
        Peer(String address) {
            super(address);
        }
    }

    private RemoteDeviceLocalTest() {
    }

    public static void main(String[] args) throws Exception {
        Bluetooth.setAddress("A1B2C3D4E5F6");
        LocalDevice local = LocalDevice.getLocalDevice();
        String localAddress = local.getBluetoothAddress();
        Bluetooth.resetAddressCalls();
        expectLocal(localAddress);
        expectLocal(localAddress.toLowerCase());
        try {
            new Peer(localAddress);
            throw new IllegalStateException("subclass local address accepted");
        } catch (IllegalArgumentException expected) {
            checks++;
        }
        RemoteDevice miss = new RemoteDevice("AABBCCDDEEFF");
        require("AABBCCDDEEFF".equals(miss.getBluetoothAddress()),
                "non-local miss address accepted");
        require(Bluetooth.addressCalls() == 0,
                "constructor used cached local address");
        System.out.println("PM-BT-MR3-LOCAL-ADDRESS pass=" + checks + " fail=0");
    }

    private static void expectLocal(String address) {
        try {
            new RemoteDevice(address);
            throw new IllegalStateException("local address accepted: " + address);
        } catch (IllegalArgumentException expected) {
            checks++;
        }
    }

    private static void require(boolean condition, String message) {
        if (!condition) {
            throw new IllegalStateException(message);
        }
        checks++;
    }
}
