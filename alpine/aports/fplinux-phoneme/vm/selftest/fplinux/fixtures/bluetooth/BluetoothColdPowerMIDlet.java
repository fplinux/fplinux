// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.bluetooth;

import javax.bluetooth.LocalDevice;
import javax.microedition.midlet.MIDlet;

public class BluetoothColdPowerMIDlet extends MIDlet {
    private void run() throws Exception {
        BluetoothProbe.require(LocalDevice.isPowerOn(),
                "cold power-on state");
        LocalDevice local = LocalDevice.getLocalDevice();
        BluetoothProbe.require(
                "665544332211".equals(local.getBluetoothAddress()),
                "cold adapter address");
        System.out.println("PM-BLUETOOTH cold on");
    }

    protected void startApp() {
        try {
            run();
        } catch (Throwable failure) {
            failure.printStackTrace();
            System.out.println("PM-BLUETOOTH FAIL " + failure);
        }
        notifyDestroyed();
    }

    protected void pauseApp() {
    }

    protected void destroyApp(boolean unconditional) {
    }
}
