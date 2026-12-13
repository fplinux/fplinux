// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.bluetooth;

import javax.bluetooth.LocalDevice;
import javax.microedition.midlet.MIDlet;

public class BluetoothColdOffMIDlet extends MIDlet {
    private void run() throws Exception {
        BluetoothProbe.require(!LocalDevice.isPowerOn(),
                "cold power-off state");
        LocalDevice local = LocalDevice.getLocalDevice();
        BluetoothProbe.require(
                "665544332211".equals(local.getBluetoothAddress()),
                "cold powered-off adapter address");
        System.out.println("PM-BLUETOOTH cold off");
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
