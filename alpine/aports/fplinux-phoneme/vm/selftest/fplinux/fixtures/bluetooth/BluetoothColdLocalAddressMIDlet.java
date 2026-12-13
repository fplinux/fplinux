// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.bluetooth;

import javax.bluetooth.LocalDevice;
import javax.bluetooth.RemoteDevice;
import javax.microedition.midlet.MIDlet;

/**
 * A cold RemoteDevice construction must wait for the delayed initial BlueZ
 * inventory, reject the local address in either case, and not power on the
 * radio.
 */
public final class BluetoothColdLocalAddressMIDlet extends MIDlet {
    private static final class Peer extends RemoteDevice {
        Peer(String address) {
            super(address);
        }
    }

    private void run() {
        Preemption.Flag flag = Preemption.start();
        try {
            new Peer("665544332211");
            throw new IllegalStateException("cold local address accepted");
        } catch (IllegalArgumentException expected) {
        }
        try {
            new Peer("665544332211".toLowerCase());
            throw new IllegalStateException(
                    "cold lowercase local address accepted");
        } catch (IllegalArgumentException expected) {
        }
        Preemption.requireRanBeforeReturn(flag);
        if (LocalDevice.isPowerOn()) {
            throw new IllegalStateException(
                    "cold address lookup powered on the radio");
        }
        System.out.println(
                "PM-BLUETOOTH cold local address rejected preempted=yes"
                + " radio=off");
    }

    protected void startApp() {
        try {
            run();
        } catch (Throwable failure) {
            failure.printStackTrace();
            System.out.println("PM-BLUETOOTH FAIL " + failure);
        } finally {
            notifyDestroyed();
        }
    }

    protected void pauseApp() {
    }

    protected void destroyApp(boolean unconditional) {
    }
}
