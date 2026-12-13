// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.bluetooth;

import javax.bluetooth.BluetoothStateException;
import javax.bluetooth.DiscoveryAgent;
import javax.bluetooth.LocalDevice;
import javax.microedition.midlet.MIDlet;

public class BluetoothPowerOffMIDlet extends MIDlet {
    private void run() throws Exception {
        LocalDevice local = LocalDevice.getLocalDevice();
        BluetoothProbe.require(
                "665544332211".equals(local.getBluetoothAddress()),
                "powered-off adapter address");
        BluetoothProbe.require("Test adapter".equals(local.getFriendlyName()),
                "powered-off adapter name");
        BluetoothProbe.require(local.getDeviceClass() != null,
                "powered-off adapter class");
        BluetoothProbe.require(!LocalDevice.isPowerOn(),
                "adapter stays powered off");
        BluetoothProbe.require(local.getDiscoverable() ==
                DiscoveryAgent.NOT_DISCOVERABLE, "powered-off discoverable");
        DiscoveryAgent agent = local.getDiscoveryAgent();
        BluetoothProbe.require(agent.retrieveDevices(DiscoveryAgent.CACHED)
                == null, "no cached device while off");
        try {
            agent.startInquiry(DiscoveryAgent.GIAC, new InquiryRecorder());
            throw new IllegalStateException("inquiry started while off");
        } catch (BluetoothStateException expected) {
        }
        System.out.println("PM-BLUETOOTH powered off");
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
