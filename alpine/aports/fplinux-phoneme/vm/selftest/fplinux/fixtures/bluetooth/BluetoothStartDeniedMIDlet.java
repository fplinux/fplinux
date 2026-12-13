// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.bluetooth;

import javax.bluetooth.BluetoothStateException;
import javax.bluetooth.DiscoveryAgent;
import javax.bluetooth.LocalDevice;
import javax.microedition.midlet.MIDlet;

public class BluetoothStartDeniedMIDlet extends MIDlet {
    private void run() throws Exception {
        DiscoveryAgent agent = LocalDevice.getLocalDevice().getDiscoveryAgent();
        BluetoothProbe.require(agent.retrieveDevices(DiscoveryAgent.CACHED)
                == null, "no cached device before denied start");
        try {
            agent.startInquiry(DiscoveryAgent.GIAC, new InquiryRecorder());
            throw new IllegalStateException("denied inquiry started");
        } catch (BluetoothStateException expected) {
        }
        BluetoothProbe.pause(200);
        BluetoothProbe.require(agent.retrieveDevices(DiscoveryAgent.CACHED)
                == null, "denied start did not cache an early observation");
        System.out.println("PM-BLUETOOTH denied clean");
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
