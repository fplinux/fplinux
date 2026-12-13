// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.bluetooth;

import java.util.Vector;
import javax.bluetooth.DeviceClass;
import javax.bluetooth.DiscoveryListener;
import javax.bluetooth.RemoteDevice;
import javax.bluetooth.ServiceRecord;

final class InquiryRecorder implements DiscoveryListener {
    final Vector devices = new Vector();
    final Vector classes = new Vector();
    final Vector order = new Vector();
    int completions;
    int result = -1;

    public void deviceDiscovered(RemoteDevice device, DeviceClass cod) {
        synchronized (this) {
            devices.addElement(device);
            classes.addElement(cod);
            order.addElement("device");
            notifyAll();
        }
    }

    public void servicesDiscovered(int transID, ServiceRecord[] records) {
    }

    public void serviceSearchCompleted(int transID, int respCode) {
    }

    public void inquiryCompleted(int discType) {
        synchronized (this) {
            completions++;
            result = discType;
            order.addElement("completed");
            notifyAll();
        }
    }

    synchronized void awaitDevice(int count) throws InterruptedException {
        long deadline = System.currentTimeMillis() + 8000;
        while (devices.size() < count) {
            long remaining = deadline - System.currentTimeMillis();
            if (remaining <= 0) {
                throw new IllegalStateException("inquiry device timed out");
            }
            wait(remaining);
        }
    }

    synchronized void awaitCompletion() throws InterruptedException {
        long deadline = System.currentTimeMillis() + 8000;
        while (completions == 0) {
            long remaining = deadline - System.currentTimeMillis();
            if (remaining <= 0) {
                throw new IllegalStateException("inquiry completion timed out");
            }
            wait(remaining);
        }
    }

    synchronized int deviceCount() {
        return devices.size();
    }

    synchronized int completionCount() {
        return completions;
    }
}
