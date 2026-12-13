// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.bluetooth;

final class BluetoothProbe {
    private BluetoothProbe() {
    }

    static void require(boolean condition, String check) {
        if (!condition) {
            throw new IllegalStateException(check);
        }
    }

    static void pause(long milliseconds) {
        try {
            Thread.sleep(milliseconds);
        } catch (InterruptedException ignored) {
        }
    }
}
