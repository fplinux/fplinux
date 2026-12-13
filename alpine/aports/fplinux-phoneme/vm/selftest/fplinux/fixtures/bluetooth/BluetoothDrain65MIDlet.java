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
 * A fast consumer drains 64 devices, then receives a 65th unique device and
 * the same 65th address again. The accepted-address set must grow past the
 * inventory count, so the duplicate is not delivered and all 65 unique
 * addresses are still reported exactly once before COMPLETED.
 */
public final class BluetoothDrain65MIDlet extends MIDlet {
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

    private static int uniqueCount(Vector devices) {
        int unique = 0;
        for (int i = 0; i < devices.size(); i++) {
            Object value = devices.elementAt(i);
            if (devices.indexOf(value) == i) {
                unique++;
            }
        }
        return unique;
    }

    protected void startApp() {
        try {
            DiscoveryAgent agent =
                    LocalDevice.getLocalDevice().getDiscoveryAgent();
            Recorder recorder = new Recorder();
            if (!agent.startInquiry(DiscoveryAgent.GIAC, recorder)) {
                throw new IllegalStateException("inquiry did not start");
            }
            recorder.await();
            int unique = uniqueCount(recorder.devices);
            if (recorder.devices.size() != 65 || unique != 65 ||
                    recorder.result != 0) {
                throw new IllegalStateException("drain result devices=" +
                        recorder.devices.size() + " unique=" + unique +
                        " completed=" + recorder.result);
            }
            System.out.println("PM-BLUETOOTH drain65 devices=65 unique=65"
                    + " completed=0");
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
