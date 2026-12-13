// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.bluetooth;

import javax.bluetooth.DiscoveryAgent;
import javax.bluetooth.DiscoveryListener;
import javax.bluetooth.LocalDevice;
import javax.microedition.midlet.MIDlet;

public class BluetoothCancelMIDlet extends MIDlet {
    private void run() throws Exception {
        DiscoveryAgent agent = LocalDevice.getLocalDevice().getDiscoveryAgent();
        InquiryRecorder recorder = new InquiryRecorder();
        BluetoothProbe.require(agent.startInquiry(DiscoveryAgent.GIAC,
                recorder), "inquiry to cancel");
        recorder.awaitDevice(1);
        BluetoothProbe.require(agent.cancelInquiry(recorder),
                "matching cancellation");
        BluetoothProbe.require(!agent.cancelInquiry(new InquiryRecorder()),
                "another listener cannot cancel");
        recorder.awaitCompletion();
        BluetoothProbe.require(recorder.completions == 1 &&
                recorder.result == DiscoveryListener.INQUIRY_TERMINATED,
                "cancellation completion");
        int seen = recorder.deviceCount();
        BluetoothProbe.pause(600);
        BluetoothProbe.require(recorder.deviceCount() == seen,
                "no device after cancellation completion");
        BluetoothProbe.require(!agent.cancelInquiry(recorder),
                "cancellation after completion");
        System.out.println("PM-BLUETOOTH cancelled once");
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
