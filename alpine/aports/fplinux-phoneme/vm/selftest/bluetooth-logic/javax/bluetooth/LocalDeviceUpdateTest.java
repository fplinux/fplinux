// SPDX-License-Identifier: GPL-2.0-only
package javax.bluetooth;

import org.fplinux.phoneme.bluetooth.LocalService;
import org.fplinux.phoneme.bluetooth.LocalServiceRecord;

/** MR3 no-op for a previously issued record after successful close. */
public final class LocalDeviceUpdateTest {
    private static int checks;

    private static final class Owner implements LocalService {
        boolean closed;
        int updates;
        ServiceRecord record;

        public ServiceRecord getServiceRecord() {
            return record;
        }

        public void updateServiceRecord(ServiceRecord value) {
            updates++;
        }

        public boolean isServiceClosed() {
            return closed;
        }
    }

    private static class TestRecord implements ServiceRecord,
            LocalServiceRecord {
        Owner owner;

        TestRecord(Owner owner) {
            this.owner = owner;
        }

        public LocalService serviceOwner() {
            return owner;
        }

        public DataElement getAttributeValue(int attrID) {
            return null;
        }

        public RemoteDevice getHostDevice() {
            return null;
        }

        public int[] getAttributeIDs() {
            return new int[0];
        }

        public boolean populateRecord(int[] attrIDs) {
            return false;
        }

        public String getConnectionURL(int security, boolean master) {
            return null;
        }

        public void setDeviceServiceClasses(int classes) {
        }

        public boolean setAttributeValue(int attrID, DataElement value) {
            return false;
        }
    }

    private static final class ForeignRecord implements ServiceRecord {
        public DataElement getAttributeValue(int attrID) {
            return null;
        }

        public RemoteDevice getHostDevice() {
            return null;
        }

        public int[] getAttributeIDs() {
            return new int[0];
        }

        public boolean populateRecord(int[] attrIDs) {
            return false;
        }

        public String getConnectionURL(int security, boolean master) {
            return null;
        }

        public void setDeviceServiceClasses(int classes) {
        }

        public boolean setAttributeValue(int attrID, DataElement value) {
            return false;
        }
    }

    private LocalDeviceUpdateTest() {
    }

    public static void main(String[] args) throws Exception {
        Owner owner = new Owner();
        TestRecord record = new TestRecord(owner);
        owner.record = record;
        LocalDevice device = LocalDevice.getLocalDevice();

        device.updateRecord(record);
        require(owner.updates == 1, "open owner update");

        owner.closed = true;
        device.updateRecord(record);
        require(owner.updates == 1, "closed owner update is a no-op");

        try {
            device.updateRecord(null);
            throw new IllegalStateException("null accepted");
        } catch (NullPointerException expected) {
            checks++;
        }
        try {
            device.updateRecord(new ForeignRecord());
            throw new IllegalStateException("foreign record accepted");
        } catch (IllegalArgumentException expected) {
            checks++;
        }
        TestRecord orphan = new TestRecord(null);
        try {
            device.updateRecord(orphan);
            throw new IllegalStateException("null owner accepted");
        } catch (IllegalArgumentException expected) {
            checks++;
        }
        System.out.println("PM-BT-MR3-UPDATE-CLOSE pass=" + checks + " fail=0");
    }

    private static void require(boolean condition, String message) {
        if (!condition) {
            throw new IllegalStateException(message);
        }
        checks++;
    }
}
