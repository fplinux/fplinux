// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.bluetooth;

/** 64 unique devices followed by a normal inquiry end. */
public final class BluetoothBurst64MIDlet extends BluetoothBurstBase {
    protected int expectedDevices() {
        return 64;
    }

    protected int expectedResult() {
        return 0;
    }

    protected String label() {
        return "64";
    }

    protected boolean startNextInquiry() {
        return false;
    }
}
