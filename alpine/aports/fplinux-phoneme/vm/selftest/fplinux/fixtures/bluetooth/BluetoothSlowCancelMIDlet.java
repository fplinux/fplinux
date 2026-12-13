// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.bluetooth;

import java.util.Vector;
import javax.bluetooth.BluetoothStateException;
import javax.bluetooth.DeviceClass;
import javax.bluetooth.DiscoveryAgent;
import javax.bluetooth.DiscoveryListener;
import javax.bluetooth.LocalDevice;
import javax.bluetooth.RemoteDevice;
import javax.bluetooth.ServiceRecord;
import javax.microedition.midlet.MIDlet;

/**
 * A slow first callback lets the native side commit a normal COMPLETED
 * terminal while device events are still queued. cancelInquiry() must then
 * return false and must not discard the remaining queued devices.
 */
public final class BluetoothSlowCancelMIDlet extends MIDlet {
    private static final class Recorder implements DiscoveryListener {
        final Vector devices = new Vector();
        DiscoveryAgent agent;
        boolean cancelResult;
        int result = -1;
        int completions;
        boolean first = true;

        public void deviceDiscovered(RemoteDevice device, DeviceClass cod) {
            if (first) {
                first = false;
                /* The fake stops discovery in this window, committing a
                 * COMPLETED terminal before this callback returns. */
                BluetoothProbe.pause(800);
                cancelResult = agent.cancelInquiry(this);
            }
            devices.addElement(device.getBluetoothAddress());
        }

        public void servicesDiscovered(int transID, ServiceRecord[] records) {
        }

        public void serviceSearchCompleted(int transID, int respCode) {
        }

        public synchronized void inquiryCompleted(int discType) {
            result = discType;
            completions++;
            notifyAll();
        }

        synchronized void await() {
            long deadline = System.currentTimeMillis() + 8000;
            while (completions == 0) {
                long remaining = deadline - System.currentTimeMillis();
                if (remaining <= 0) {
                    throw new IllegalStateException("inquiry completion timeout");
                }
                try {
                    wait(remaining);
                } catch (InterruptedException failure) {
                    throw new IllegalStateException("inquiry interrupted");
                }
            }
            if (completions != 1) {
                throw new IllegalStateException(
                        "inquiry completion count " + completions);
            }
        }
    }

    protected void startApp() {
        try {
            DiscoveryAgent agent =
                    LocalDevice.getLocalDevice().getDiscoveryAgent();
            Recorder recorder = new Recorder();
            recorder.agent = agent;
            if (!agent.startInquiry(DiscoveryAgent.GIAC, recorder)) {
                throw new IllegalStateException("inquiry did not start");
            }
            recorder.await();
            if (recorder.cancelResult) {
                throw new IllegalStateException(
                        "cancel accepted a committed terminal");
            }
            if (recorder.devices.size() != 3 || recorder.result != 0) {
                throw new IllegalStateException("slow cancel devices=" +
                        recorder.devices.size() +
                        " completed=" + recorder.result);
            }
            System.out.println("PM-BLUETOOTH slowcancel cancelled=no"
                    + " devices=3 completed=0");
        } catch (BluetoothStateException failure) {
            failure.printStackTrace();
        } finally {
            notifyDestroyed();
        }
    }

    protected void pauseApp() {
    }

    protected void destroyApp(boolean unconditional) {
    }
}
