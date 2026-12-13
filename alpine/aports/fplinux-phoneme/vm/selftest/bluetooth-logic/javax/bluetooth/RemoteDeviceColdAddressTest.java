// SPDX-License-Identifier: GPL-2.0-only
package javax.bluetooth;

import org.fplinux.phoneme.bluetooth.Bluetooth;

/**
 * Cold RemoteDevice constructor check: the first subclass construction
 * performs exactly one native address0 lookup, rejects the local address in
 * either case, and later constructions use the cached value.
 */
public final class RemoteDeviceColdAddressTest {
    private static final class Peer extends RemoteDevice {
        Peer(String address) {
            super(address);
        }
    }

    private static int checks;

    public static void main(String[] args) {
        Bluetooth.resetAddressCalls();
        String local = "001122334455";
        expectLocal(local.toLowerCase());
        require(Bluetooth.addressCalls() == 1, "cold lookup once");
        expectLocal(local);
        require(Bluetooth.addressCalls() == 1, "cached lookup");
        require(new RemoteDevice("AABBCCDDEEFF") != null,
                "non-local address accepted");
        require(Bluetooth.addressCalls() == 1, "non-local uses cache");
        System.out.println("PM-BT-MR3-COLD-ADDRESS pass=" + checks + " fail=0");
    }

    private static void expectLocal(String address) {
        try {
            new Peer(address);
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
