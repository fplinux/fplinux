// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.bluetooth;

/** A second Java thread that must run while a native call waits for BlueZ. */
final class Preemption {
    private Preemption() {
    }

    static final class Flag implements Runnable {
        volatile boolean ran;

        public void run() {
            BluetoothProbe.pause(60);
            ran = true;
        }
    }

    static Flag start() {
        Flag flag = new Flag();
        new Thread(flag).start();
        return flag;
    }

    static void requireRanBeforeReturn(Flag flag) {
        if (!flag.ran) {
            throw new IllegalStateException(
                    "native wait did not run the other thread before return");
        }
    }
}
