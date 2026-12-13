// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.bluetooth;

import javax.bluetooth.DiscoveryAgent;
import javax.bluetooth.DiscoveryListener;
import javax.bluetooth.LocalDevice;
import javax.bluetooth.RemoteDevice;
import javax.microedition.midlet.MIDlet;

public class BluetoothRepeatMIDlet extends MIDlet {
    private void run() throws Exception {
        DiscoveryAgent agent = LocalDevice.getLocalDevice().getDiscoveryAgent();
        for (int round = 0; round < 2; round++) {
            InquiryRecorder recorder = new InquiryRecorder();
            BluetoothProbe.require(agent.startInquiry(DiscoveryAgent.GIAC,
                    recorder), "repeated inquiry starts");
            recorder.awaitCompletion();
            BluetoothProbe.require(recorder.completions == 1 &&
                    recorder.result == DiscoveryListener.INQUIRY_COMPLETED,
                    "repeated inquiry completed");
            BluetoothProbe.require(recorder.devices.size() == 1,
                    "repeated inquiry reports the peer");
            RemoteDevice device =
                    (RemoteDevice) recorder.devices.elementAt(0);
            BluetoothProbe.require(
                    "AABBCCDDEEFF".equals(device.getBluetoothAddress()),
                    "repeated inquiry peer address");
            System.out.println("PM-BLUETOOTH repeat " + round);
        }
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
