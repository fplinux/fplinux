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
 * Deterministic DeviceFound burst checks against the private BlueZ peer.
 *
 * <p>64 unique devices followed by a normal stop must deliver all 64 and a
 * COMPLETED callback. 65 unique devices must deliver the 64 already queued,
 * then exactly one ERROR. The second form starts another inquiry afterwards
 * to prove the session was released.</p>
 */
abstract class BluetoothBurstBase extends MIDlet {
    private static final int COMPLETED = 0;
    private static final int ERROR = 7;

    private static final class Recorder implements DiscoveryListener {
        final Vector devices = new Vector();
        int result = -1;
        int completions;

        public void deviceDiscovered(RemoteDevice device, DeviceClass cod) {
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

    protected abstract int expectedDevices();

    protected abstract int expectedResult();

    protected abstract String label();

    protected abstract boolean startNextInquiry();

    private static DiscoveryAgent agent() throws BluetoothStateException {
        return LocalDevice.getLocalDevice().getDiscoveryAgent();
    }

    private static Recorder runInquiry(DiscoveryAgent agent)
            throws BluetoothStateException {
        Recorder recorder = new Recorder();
        if (!agent.startInquiry(DiscoveryAgent.GIAC, recorder)) {
            throw new IllegalStateException("inquiry did not start");
        }
        recorder.await();
        return recorder;
    }

    protected void startApp() {
        try {
            DiscoveryAgent agent = agent();
            Recorder first = runInquiry(agent);
            if (first.devices.size() != expectedDevices() ||
                    first.result != expectedResult()) {
                throw new IllegalStateException("burst result devices=" +
                        first.devices.size() + " completed=" + first.result);
            }
            System.out.println("PM-BLUETOOTH burst" + label() +
                    " devices=" + first.devices.size() +
                    " completed=" + first.result);
            if (startNextInquiry()) {
                BluetoothProbe.pause(800);
                Recorder next = runInquiry(agent);
                if (next.devices.size() != 1 || next.result != COMPLETED) {
                    throw new IllegalStateException(
                            "post-overflow inquiry devices=" +
                            next.devices.size() +
                            " completed=" + next.result);
                }
                System.out.println(
                        "PM-BLUETOOTH burst" + label() +
                        " next devices=1 completed=0");
            }
        } catch (Exception failure) {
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
