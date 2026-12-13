// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.bluetooth.logic;

import javax.bluetooth.BluetoothStateException;
import javax.bluetooth.DeviceClass;
import javax.bluetooth.DiscoveryAgent;
import javax.bluetooth.DiscoveryListener;
import javax.bluetooth.LocalDevice;
import javax.bluetooth.RemoteDevice;
import javax.bluetooth.ServiceRecord;
import org.fplinux.phoneme.bluetooth.Bluetooth;

/**
 * Host-JDK checks of the JSR-82 callback rules. The native bridge is replaced
 * by org.fplinux.phoneme.bluetooth.Bluetooth; the real BlueZ boundary is
 * covered separately.
 */
public class BluetoothLogicTest {
    private static final class Peer extends RemoteDevice {
        Peer(String address) {
            super(address);
        }
    }

    private static final class Recorder implements DiscoveryListener {
        int completions;
        int result = -1;
        Thread callbackThread;
        final java.util.Vector devices = new java.util.Vector();
        final java.util.Vector order = new java.util.Vector();

        public void deviceDiscovered(RemoteDevice device, DeviceClass cod) {
            synchronized (this) {
                devices.addElement(device.getBluetoothAddress());
                order.addElement("device");
            }
        }

        public void servicesDiscovered(int transID, ServiceRecord[] records) {
        }

        public void serviceSearchCompleted(int transID, int respCode) {
        }

        public synchronized void inquiryCompleted(int discType) {
            completions++;
            result = discType;
            callbackThread = Thread.currentThread();
            order.addElement("completed");
            notifyAll();
        }

        synchronized void await() throws InterruptedException {
            long deadline = System.currentTimeMillis() + 5000;
            while (completions == 0) {
                long remaining = deadline - System.currentTimeMillis();
                if (remaining <= 0) {
                    throw new IllegalStateException("inquiry callback timed out");
                }
                wait(remaining);
            }
        }
    }

    private static void require(boolean condition, String check) {
        if (!condition) {
            throw new IllegalStateException(check);
        }
    }

    public static void main(String[] args) throws Exception {
        LocalDevice local = LocalDevice.getLocalDevice();
        require("001122334455".equals(local.getBluetoothAddress()),
                "local address");
        require("Test phone".equals(local.getFriendlyName()), "local name");
        require(local.getDeviceClass() != null &&
                local.getDeviceClass().getMajorDeviceClass() == 0x0200,
                "local class");
        Bluetooth.deviceClass = 0x20020C;
        require(local.getDeviceClass().getServiceClasses() == 0x200000,
                "local class follows service changes");
        Bluetooth.deviceClass = 0x5A020C;
        require(LocalDevice.isPowerOn(), "power state");
        require(local.getDiscoverable() == DiscoveryAgent.GIAC,
                "discoverable mode");
        require(local.setDiscoverable(DiscoveryAgent.LIAC) &&
                local.getDiscoverable() == DiscoveryAgent.LIAC &&
                Bluetooth.discoverableTimeout == 60, "limited mode and timeout");
        int calls = Bluetooth.discoverableCalls;
        require(!local.setDiscoverable(0x9E8B01) &&
                Bluetooth.discoverableCalls == calls, "unsupported access code");
        try {
            local.setDiscoverable(1);
            throw new IllegalStateException("invalid discoverable mode");
        } catch (IllegalArgumentException expected) {
        }
        require(local.setDiscoverable(DiscoveryAgent.NOT_DISCOVERABLE) &&
                local.getDiscoverable() == DiscoveryAgent.NOT_DISCOVERABLE &&
                Bluetooth.discoverableTimeout == 0, "hidden mode");
        require(local.setDiscoverable(DiscoveryAgent.GIAC) &&
                local.getDiscoverable() == DiscoveryAgent.GIAC, "general mode");
        require(local.getDiscoveryAgent() == local.getDiscoveryAgent(),
                "one discovery agent");

        DiscoveryAgent agent = local.getDiscoveryAgent();
        RemoteDevice[] cached = agent.retrieveDevices(DiscoveryAgent.CACHED);
        require(cached != null && cached.length == 1 &&
                "AABBCCDDEEFF".equals(cached[0].getBluetoothAddress()),
                "cached devices");
        require(agent.retrieveDevices(DiscoveryAgent.PREKNOWN) == null,
                "preknown devices");
        try {
            agent.retrieveDevices(2);
            throw new IllegalStateException("bad device list option");
        } catch (IllegalArgumentException expected) {
        }
        require("Nearby phone".equals(
                new Peer("AABBCCDDEEFF").getFriendlyName(false)),
                "cached remote name");
        require(new Peer("112233445566").getFriendlyName(false) == null,
                "unknown remote name");
        require(new Peer("AABBCCDDEEFF").getFriendlyName(true) == null,
                "unsupported remote name request");

        try {
            agent.startInquiry(0, new Recorder());
            throw new IllegalStateException("bad inquiry access code");
        } catch (IllegalArgumentException expected) {
        }
        try {
            agent.startInquiry(DiscoveryAgent.GIAC, null);
            throw new IllegalStateException("null inquiry listener");
        } catch (NullPointerException expected) {
        }
        require(!agent.startInquiry(DiscoveryAgent.LIAC, new Recorder()),
                "limited inquiry is not supported");

        Recorder first = new Recorder();
        require(agent.startInquiry(DiscoveryAgent.GIAC, first),
                "general inquiry starts");
        try {
            agent.startInquiry(DiscoveryAgent.GIAC, new Recorder());
            throw new IllegalStateException("overlapping inquiry");
        } catch (BluetoothStateException expected) {
        }
        Bluetooth.device("AABBCCDDEEFF", 0x5A020C);
        Bluetooth.complete(DiscoveryListener.INQUIRY_COMPLETED);
        first.await();
        require(first.completions == 1 &&
                first.result == DiscoveryListener.INQUIRY_COMPLETED,
                "inquiry completion");
        require(first.devices.size() == 1 &&
                "AABBCCDDEEFF".equals(first.devices.elementAt(0)),
                "inquiry device");
        require(first.order.elementAt(0).equals("device") &&
                first.order.elementAt(1).equals("completed"),
                "device before completion");
        require(first.callbackThread != Thread.currentThread(),
                "callback off the caller thread");

        Recorder canceled = new Recorder();
        require(agent.startInquiry(DiscoveryAgent.GIAC, canceled),
                "inquiry to cancel");
        Bluetooth.device("112233445566", 0x5A020C);
        require(agent.cancelInquiry(canceled), "matching cancellation");
        require(!agent.cancelInquiry(new Recorder()),
                "other listener cannot cancel");
        canceled.await();
        require(canceled.completions == 1 &&
                canceled.result == DiscoveryListener.INQUIRY_TERMINATED,
                "cancellation completion");
        int seen = canceled.devices.size();
        Thread.sleep(200);
        require(canceled.devices.size() == seen,
                "no device after cancellation completion");
        require(!agent.cancelInquiry(canceled), "inquiry already finished");

        Chain chain = new Chain();
        require(agent.startInquiry(DiscoveryAgent.GIAC, chain),
                "first chained inquiry");
        Bluetooth.complete(DiscoveryListener.INQUIRY_COMPLETED);
        chain.awaitStarted();
        require(chain.started, "inquiry starts from completion callback");
        Bluetooth.device("AABBCCDDEEFF", 0x5A020C);
        Bluetooth.complete(DiscoveryListener.INQUIRY_COMPLETED);
        chain.second.await();
        require(chain.second.completions == 1 &&
                chain.second.devices.size() == 1,
                "chained inquiry callbacks");

        Bluetooth.setPowered(false);
        require(!LocalDevice.isPowerOn(), "powered-off state");
        try {
            agent.startInquiry(DiscoveryAgent.GIAC, new Recorder());
            throw new IllegalStateException("inquiry with Bluetooth off");
        } catch (BluetoothStateException expected) {
        }
        Bluetooth.setPowered(true);

        System.out.println("PM-BLUETOOTH-LOGIC callbacks once, cancellation, reuse");
    }

    private static final class Chain implements DiscoveryListener {
        final Recorder second = new Recorder();
        boolean started;
        boolean waited;

        public void deviceDiscovered(RemoteDevice device, DeviceClass cod) {
        }

        public void servicesDiscovered(int transID, ServiceRecord[] records) {
        }

        public void serviceSearchCompleted(int transID, int respCode) {
        }

        public synchronized void inquiryCompleted(int discType) {
            try {
                started = LocalDevice.getLocalDevice().getDiscoveryAgent()
                        .startInquiry(DiscoveryAgent.GIAC, second);
            } catch (BluetoothStateException failure) {
                started = false;
            }
            notifyAll();
        }

        synchronized void awaitStarted() throws InterruptedException {
            long deadline = System.currentTimeMillis() + 5000;
            while (!waited && started == false &&
                   System.currentTimeMillis() < deadline) {
                wait(deadline - System.currentTimeMillis());
            }
            waited = true;
        }
    }
}
