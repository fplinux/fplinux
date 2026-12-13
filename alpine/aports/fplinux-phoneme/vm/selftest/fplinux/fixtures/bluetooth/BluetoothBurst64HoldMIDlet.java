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
 * A slow first callback holds one device while exactly 64 more addresses and
 * the normal inquiry completion are queued behind it. The queue is full but
 * does not overflow; all 65 callbacks must arrive in prefix order, followed
 * by exactly one COMPLETED and no error.
 */
public final class BluetoothBurst64HoldMIDlet extends MIDlet {
    private static final class Recorder implements DiscoveryListener {
        final Vector devices = new Vector();
        int result = -1;
        int completions;
        boolean first = true;

        public void deviceDiscovered(RemoteDevice device, DeviceClass cod) {
            if (first) {
                first = false;
                /* The fake emits this event, waits for the callback to take
                 * it, then queues 64 addresses and stops discovery normally
                 * before this callback returns. */
                BluetoothProbe.pause(2000);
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

    private static int uniqueCount(Vector devices) {
        int unique = 0;
        for (int i = 0; i < devices.size(); i++) {
            if (devices.indexOf(devices.elementAt(i)) == i) {
                unique++;
            }
        }
        return unique;
    }

    private static String burstAddress(int index) {
        String hex = Integer.toHexString(index & 0xFF).toUpperCase();
        if (hex.length() == 1) {
            hex = "0" + hex;
        }
        return "0200000000" + hex;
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
            /* Catch a second terminal arriving after the first wakeup. */
            BluetoothProbe.pause(300);
            int unique = uniqueCount(recorder.devices);
            boolean prefix = recorder.devices.size() == 65;
            for (int i = 0; prefix && i < 65; i++) {
                prefix = burstAddress(i).equals(
                        recorder.devices.elementAt(i));
            }
            if (recorder.result != 0 || !prefix || unique != 65 ||
                    recorder.completions != 1) {
                throw new IllegalStateException("burst64hold result devices=" +
                        recorder.devices.size() + " unique=" + unique +
                        " prefix=" + prefix + " completions=" +
                        recorder.completions + " completed=" +
                        recorder.result);
            }
            System.out.println("PM-BLUETOOTH burst64hold devices=65"
                    + " unique=65 prefix=yes completed=0");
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
