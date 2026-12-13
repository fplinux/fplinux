// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.bluetooth.logic;

import javax.bluetooth.BluetoothStateException;
import javax.bluetooth.DeviceClass;
import javax.bluetooth.DiscoveryAgent;
import javax.bluetooth.DiscoveryListener;
import javax.bluetooth.LocalDevice;
import javax.bluetooth.RemoteDevice;
import javax.bluetooth.ServiceRecord;
import javax.bluetooth.UUID;
import org.fplinux.phoneme.bluetooth.Bluetooth;

/**
 * Host checks of the JSR-82 service-search argument, callback and transaction
 * rules; the native SDP packet path is covered by the focused backend and the
 * radio run.
 */
public class SdpLogicTest {
    private static final class Peer extends RemoteDevice {
        Peer(String address) {
            super(address);
        }
    }

    private static final class Listener implements DiscoveryListener {
        final java.util.Vector order = new java.util.Vector();
        int completion = -1;
        int completions;
        ServiceRecord[] records;

        public void deviceDiscovered(RemoteDevice device, DeviceClass cod) {
        }

        public synchronized void servicesDiscovered(int transID,
                ServiceRecord[] servRecord) {
            records = servRecord;
            order.addElement("records");
        }

        public synchronized void serviceSearchCompleted(int transID,
                int respCode) {
            completion = respCode;
            completions++;
            order.addElement("completed");
            notifyAll();
        }

        public synchronized void inquiryCompleted(int discType) {
        }

        synchronized int await() throws InterruptedException {
            long deadline = System.currentTimeMillis() + 5000;
            while (completions == 0) {
                long remaining = deadline - System.currentTimeMillis();
                if (remaining <= 0) {
                    throw new IllegalStateException("SDP callback timed out");
                }
                wait(remaining);
            }
            return completion;
        }
    }

    private static void require(boolean condition, String check) {
        if (!condition) {
            throw new IllegalStateException(check);
        }
    }

    public static void main(String[] args) throws Exception {
        LocalDevice local = LocalDevice.getLocalDevice();
        DiscoveryAgent agent = local.getDiscoveryAgent();
        Peer peer = new Peer("AABBCCDDEEFF");

        Listener firstListener = new Listener();
        int first = agent.searchServices(null,
                new UUID[] { new UUID(0x1101L) }, peer, firstListener);
        require(first > 0, "valid search transaction");
        try {
            agent.searchServices(null,
                    new UUID[] { new UUID(0x1101L) }, peer, new Listener());
            throw new IllegalStateException("second concurrent search");
        } catch (BluetoothStateException expected) {
        }
        Bluetooth.serviceCompleted(first,
                DiscoveryListener.SERVICE_SEARCH_COMPLETED);
        require(firstListener.await() ==
                DiscoveryListener.SERVICE_SEARCH_COMPLETED,
                "first completion code");

        Listener repeatListener = new Listener();
        int repeat = agent.searchServices(null,
                new UUID[] { new UUID(0x1101L) }, peer, repeatListener);
        require(repeat > 0, "search after completion");
        Bluetooth.serviceCompleted(repeat, DiscoveryListener.SERVICE_SEARCH_COMPLETED);
        require(repeatListener.await() ==
                DiscoveryListener.SERVICE_SEARCH_COMPLETED,
                "repeated completion code");

        Listener ordered = new Listener();
        int trans = agent.searchServices(new int[] { 0x0100 },
                new UUID[] { new UUID(0x1101L) }, peer, ordered);
        Bluetooth.serviceRecords(trans, 1);
        Bluetooth.serviceCompleted(trans, DiscoveryListener.SERVICE_SEARCH_COMPLETED);
        require(ordered.await() == DiscoveryListener.SERVICE_SEARCH_COMPLETED,
                "normal completion code");
        require(ordered.order.size() == 2 &&
                "records".equals(ordered.order.elementAt(0)) &&
                "completed".equals(ordered.order.elementAt(1)),
                "records before completion");
        require(ordered.records != null && ordered.records.length == 0,
                "empty result array");

        Listener canceled = new Listener();
        int cancelID = agent.searchServices(null,
                new UUID[] { new UUID(0x1101L) }, peer, canceled);
        require(agent.cancelServiceSearch(cancelID), "active cancellation");
        require(!agent.cancelServiceSearch(cancelID), "second cancellation");
        require(canceled.await() == DiscoveryListener.SERVICE_SEARCH_TERMINATED,
                "terminated completion");
        require(canceled.order.size() == 1,
                "no result after terminated");

        int[] attrs59 = new int[59];
        for (int i = 0; i < attrs59.length; i++) {
            attrs59[i] = i;
        }
        Listener limitListener = new Listener();
        int limitTrans = agent.searchServices(attrs59,
                new UUID[] { new UUID(0x1101L) }, peer, limitListener);
        Bluetooth.serviceCompleted(limitTrans,
                DiscoveryListener.SERVICE_SEARCH_COMPLETED);
        require(limitListener.await() ==
                DiscoveryListener.SERVICE_SEARCH_COMPLETED,
                "59 requested attributes accepted");
        int[] attrs60 = new int[60];
        for (int i = 0; i < attrs60.length; i++) {
            attrs60[i] = i;
        }
        expectIllegal(agent, attrs60,
                new UUID[] { new UUID(0x1101L) }, peer);

        expectIllegal(agent, null, null, peer);
        expectIllegal(agent, null, new UUID[0], peer);
        expectIllegal(agent, null, new UUID[] { null }, peer);
        expectIllegal(agent, null,
                new UUID[] { new UUID(0x1101L), new UUID(0x1101L) }, peer);
        expectIllegal(agent, new int[] { 0x10000 },
                new UUID[] { new UUID(0x1101L) }, peer);
        expectIllegal(agent, new int[] { 1, 1 },
                new UUID[] { new UUID(0x1101L) }, peer);
        expectIllegal(agent, new int[0],
                new UUID[] { new UUID(0x1101L) }, peer);

        UUID[] many = new UUID[13];
        for (int i = 0; i < many.length; i++) {
            many[i] = new UUID(0x1100L + i);
        }
        try {
            agent.searchServices(null, many, peer, new Listener());
            throw new IllegalStateException("too many UUIDs");
        } catch (BluetoothStateException expected) {
        }

        try {
            agent.selectService(new UUID(0x1101L),
                    ServiceRecord.NOAUTHENTICATE_NOENCRYPT, true);
            throw new IllegalStateException("master role was accepted");
        } catch (BluetoothStateException expected) {
        }

        selectEarly(agent, peer);

        Bluetooth.setInquiryDelay(400);
        final String[] selected = new String[1];
        final Throwable[] selectedFailure = new Throwable[1];
        Thread cold = new Thread(new Runnable() {
            public void run() {
                try {
                    selected[0] = agent.selectService(
                            new UUID(0x1101L),
                            ServiceRecord.NOAUTHENTICATE_NOENCRYPT, false);
                } catch (Throwable failure) {
                    selectedFailure[0] = failure;
                }
            }
        });
        cold.start();
        require(Bluetooth.awaitInquiryStart(2000),
                "cold select entered native start");
        try {
            agent.startInquiry(DiscoveryAgent.GIAC, new Listener());
            throw new IllegalStateException("concurrent public inquiry accepted");
        } catch (BluetoothStateException expected) {
        }
        try {
            agent.searchServices(null,
                    new UUID[] { new UUID(0x1101L) }, peer, new Listener());
            throw new IllegalStateException("concurrent search accepted");
        } catch (BluetoothStateException expected) {
        }
        Bluetooth.complete(DiscoveryListener.INQUIRY_COMPLETED);
        for (int i = 0; i < 100 && cold.isAlive(); i++) {
            Thread.sleep(20);
        }
        require(!cold.isAlive(), "cold select did not finish");
        require(selectedFailure[0] == null && selected[0] == null,
                "cold select no-match result");
        Bluetooth.abandonInquiry0();
        Bluetooth.setInquiryDelay(0);

        System.out.println("PM-BLUETOOTH-SDP-LOGIC arguments, order, cancel, reuse");
    }

    private static void selectEarly(DiscoveryAgent agent, Peer peer)
            throws Exception {
        UUID uuid = new UUID(0x1101L);
        Bluetooth.resetSelect();
        Bluetooth.selectHandle = Bluetooth.SELECT_RESULT;
        Bluetooth.selectMore = true;
        Bluetooth.selectFirstUuid = 0x1101;
        Bluetooth.inquiryCompletionPending = true;
        require(("btspp://AABBCCDDEEFF:7;authenticate=false;encrypt=false;"
                + "master=false").equals(agent.selectService(uuid,
                        ServiceRecord.NOAUTHENTICATE_NOENCRYPT, false)),
                "first whole record selected");
        require(Bluetooth.selectSyncCalls == 1,
                "one select start for the first record");
        require(Bluetooth.selectContinueCalls == 0,
                "no continuation before the first decision");
        require(Bluetooth.selectFreeCalls == 1,
                "first select result freed");

        Bluetooth.resetSelect();
        Bluetooth.selectHandle = Bluetooth.SELECT_RESULT;
        Bluetooth.selectMore = true;
        Bluetooth.inquiryCompletionPending = true;
        require(("btspp://AABBCCDDEEFF:8;authenticate=false;encrypt=false;"
                + "master=false").equals(agent.selectService(uuid,
                        ServiceRecord.NOAUTHENTICATE_NOENCRYPT, false)),
                "second, different record selected after rejection");
        require(Bluetooth.selectContinueCalls == 1,
                "unsuitable first record resumed once");
        require(Bluetooth.selectFreeCalls == 1,
                "resumed select result freed");

        Bluetooth.resetSelect();
        Bluetooth.selectHandle = Bluetooth.SELECT_RESULT;
        Bluetooth.inquiryCompletionPending = true;
        require(agent.selectService(uuid,
                ServiceRecord.NOAUTHENTICATE_NOENCRYPT, false) == null,
                "complete response without a match returns null");
        require(Bluetooth.selectContinueCalls == 1,
                "completed response checked once");
        require(Bluetooth.selectFreeCalls == 1,
                "no-match select result freed");
        Bluetooth.resetSelect();
    }

    private static void expectIllegal(DiscoveryAgent agent, int[] attrs,
            UUID[] uuids, RemoteDevice peer) throws Exception {
        try {
            agent.searchServices(attrs, uuids, peer, new Listener());
            throw new IllegalStateException("invalid search accepted");
        } catch (IllegalArgumentException expected) {
        } catch (NullPointerException expected) {
        }
    }
}
