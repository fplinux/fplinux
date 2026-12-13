// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth;

import java.util.Vector;
import javax.bluetooth.BluetoothStateException;
import org.fplinux.phoneme.bluetooth.sdp.remote.SdpValueMapper;

/**
 * Host-side stand-in for the native BlueZ bridge. The callback rules of
 * javax.bluetooth run on the host JDK against this peer; the ARM build uses
 * the KNI implementation instead.
 */
public final class Bluetooth {
    public static final int EVENT_DEVICE = 1;
    public static final int EVENT_COMPLETED = 2;
    public static final int EVENT_SERVICE_RECORDS = 3;
    public static final int EVENT_SERVICE_COMPLETED = 4;

    public static final int SERVICE_OK = 0;
    public static final int SERVICE_BUSY = -1;
    public static final int SERVICE_RADIO = -2;
    public static final int SERVICE_INVALID = -3;
    public static final int SERVICE_NOMEM = -4;
    public static final int SERVICE_IO = -5;
    public static final int SERVICE_NOT_FOUND = -6;

    private static final Vector events = new Vector();
    private static final SdpValueMapper.Result[] results =
            new SdpValueMapper.Result[8];
    private static boolean inquiryActive;
    private static boolean serviceActive;
    private static int serviceTrans;
    private static boolean poweredOn = true;
    private static int starts;
    private static String address = "001122334455";
    private static boolean addressError;
    private static boolean addressAbsent;
    private static int addressCalls;
    private static int inquiryDelayMs;
    private static boolean inquiryEntered;
    public static int[] lastSearchAttrs;
    public static int[] lastPopulateAttrs;
    public static int populateResult = SERVICE_NOT_FOUND;

    /* Scripted selectService bridge for the SdpLogicTest regression. */
    public static final int SELECT_RESULT = 2;
    public static int selectHandle;
    public static boolean selectMore;
    public static int selectFirstUuid = 0x1100;
    public static int selectRecord;
    public static int selectSyncCalls;
    public static int selectContinueCalls;
    public static int selectFreeCalls;
    public static boolean inquiryCompletionPending;

    private static final int[] SELECT_TYPE = {
        1, 6, 3, 6, 6, 3, 6, 3, 1,
        1, 6, 3, 6, 6, 3, 6, 3, 1
    };
    private static final int[] SELECT_SIZE = {
        2, 5, 1, 5, 5, 1, 5, 1, 0,
        2, 5, 1, 5, 5, 1, 5, 1, 0
    };
    private static final int[] SELECT_OFFSET = {
        0, 0, 4, 0, 0, 6, 0, 8, 10,
        11, 11, 15, 11, 11, 17, 11, 19, 21
    };
    private static final int[] SELECT_LENGTH = {
        4, 0, 2, 0, 0, 2, 0, 2, 1,
        4, 0, 2, 0, 0, 2, 0, 2, 1
    };
    private static final int[] SELECT_CHILD = {
        0xFFFF, 2, 0xFFFF, 4, 5, 0xFFFF, 7, 0xFFFF, 0xFFFF,
        0xFFFF, 11, 0xFFFF, 13, 14, 0xFFFF, 16, 0xFFFF, 0xFFFF
    };
    private static final int[] SELECT_COUNT = {
        0, 1, 0, 2, 1, 0, 2, 0, 0,
        0, 1, 0, 2, 1, 0, 2, 0, 0
    };
    private static final int[] SELECT_NEXT = {
        0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 6, 0xFFFF, 0xFFFF, 8, 0xFFFF,
        0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 15, 0xFFFF, 0xFFFF, 17, 0xFFFF
    };
    private static final int[] SELECT_ATTR_IDS = {
        0x0000, 0x0001, 0x0004, 0x0000, 0x0001, 0x0004
    };
    private static final int[] SELECT_ATTR_VALUES = {
        0, 1, 3, 9, 10, 12
    };

    public static synchronized void resetSelect() {
        selectHandle = 0;
        selectMore = false;
        selectFirstUuid = 0x1100;
        selectRecord = 0;
        selectSyncCalls = 0;
        selectContinueCalls = 0;
        selectFreeCalls = 0;
        inquiryCompletionPending = false;
    }

    private Bluetooth() {
    }

    public static final class Event {
        public int type;
        public String address;
        public int deviceClass;
        public int result;
        public int transID;
        public int recordCount;
        public int resultHandle;
    }

    public static boolean ensure0() {
        return true;
    }

    public static boolean isPowerOn0() {
        return poweredOn;
    }

    public static String address0() {
        addressCalls++;
        if (addressError) {
            throw new OutOfMemoryError("address0");
        }
        return address;
    }

    public static synchronized void setAddress(String value) {
        address = value;
    }

    public static synchronized void setAddressError(boolean value) {
        addressError = value;
    }

    public static synchronized void setAddressAbsent(boolean value) {
        addressAbsent = value;
    }

    public static boolean addressAbsent0() {
        return addressAbsent;
    }

    public static synchronized void resetAddressCalls() {
        addressCalls = 0;
    }

    public static synchronized int addressCalls() {
        return addressCalls;
    }

    public static String name0() {
        return "Test phone";
    }

    public static String cachedName0(String address) {
        return "AABBCCDDEEFF".equals(address) ? "Nearby phone" : null;
    }

    public static String remoteName0(String address, boolean alwaysAsk) {
        if (!alwaysAsk && "AABBCCDDEEFF".equals(address)) {
            return "Nearby phone";
        }
        return null;
    }

    public static int deviceClass = 0x5A020C;

    public static int class0() {
        return deviceClass;
    }

    public static int trusted0(String address) {
        return -1;
    }

    public static int linkState0(String address) {
        return -1;
    }

    public static int discoverableMode = 0x9E8B33;
    public static int discoverableCalls;
    public static int discoverableTimeout;

    public static int discoverable0() {
        return discoverableMode;
    }

    public static boolean setDiscoverable0(int mode, int timeout)
            throws BluetoothStateException {
        discoverableCalls++;
        discoverableTimeout = timeout;
        discoverableMode = mode == 0 ? 0 : mode == 1 ? 0x9E8B33 : 0x9E8B00;
        return true;
    }

    public static String[] retrieve0(int option) {
        if (option == 0) {
            return new String[] { "AABBCCDDEEFF" };
        }
        return null;
    }

    public static boolean startInquiry0() throws BluetoothStateException {
        if (!poweredOn) {
            throw new BluetoothStateException("off");
        }
        int delay;
        synchronized (events) {
            inquiryEntered = true;
            delay = inquiryDelayMs;
            events.notifyAll();
        }
        if (delay > 0) {
            try {
                Thread.sleep(delay);
            } catch (InterruptedException ignored) {
            }
        }
        synchronized (events) {
            inquiryActive = true;
            starts++;
        }
        if (inquiryCompletionPending) {
            complete(0);
        }
        return true;
    }

    public static void setInquiryDelay(int milliseconds) {
        synchronized (events) {
            inquiryDelayMs = milliseconds;
            inquiryEntered = false;
        }
    }

    public static boolean awaitInquiryStart(long timeoutMs) {
        long deadline = System.currentTimeMillis() + timeoutMs;
        synchronized (events) {
            while (!inquiryEntered) {
                long remaining = deadline - System.currentTimeMillis();
                if (remaining <= 0) {
                    return false;
                }
                try {
                    events.wait(remaining);
                } catch (InterruptedException ignored) {
                }
            }
            return true;
        }
    }

    public static boolean cancelInquiry0() {
        complete(5);
        return true;
    }

    public static boolean abandonInquiry0() {
        synchronized (events) {
            events.removeAllElements();
            inquiryActive = false;
            serviceActive = false;
        }
        return true;
    }

    public static int serviceSearch0(String address, byte[][] uuids,
                                     int[] attrs, int transID) {
        synchronized (events) {
            if (serviceActive) {
                return SERVICE_BUSY;
            }
            lastSearchAttrs = attrs == null ? null : (int[]) attrs.clone();
            serviceActive = true;
            serviceTrans = transID;
            return SERVICE_OK;
        }
    }

    public static boolean serviceCancel0(int transID) {
        synchronized (events) {
            if (!serviceActive || serviceTrans != transID) {
                return false;
            }
            serviceCompleted(transID, 2);
            return true;
        }
    }

    public static int servicePopulate0(String address, int handle,
                                       int[] attrs) {
        lastPopulateAttrs = attrs == null ? null : (int[]) attrs.clone();
        return serviceResult(populateResult) == null
                ? SERVICE_NOT_FOUND : populateResult;
    }

    public static int serviceSelectSync0(String address, byte[][] uuids,
                                         int[] attrs) {
        selectSyncCalls++;
        return selectHandle;
    }

    public static int serviceSelectContinue0(int result) {
        selectContinueCalls++;
        if (!selectMore) {
            return SERVICE_NOT_FOUND;
        }
        selectMore = false;
        selectRecord = 1;
        return selectHandle;
    }

    private static int selectIndex(int value) {
        return selectRecord * 9 + value;
    }

    private static boolean selectValue(int value) {
        return value >= 0 && value < SELECT_TYPE.length;
    }

    public static void setServiceResult(int handle,
                                        SdpValueMapper.Result result) {
        if (handle < 0 || handle >= results.length) {
            throw new IllegalArgumentException("result handle");
        }
        results[handle] = result;
    }

    private static SdpValueMapper.Result serviceResult(int handle) {
        return handle >= 0 && handle < results.length ? results[handle] : null;
    }

    public static byte[] serviceResultRaw0(int result) {
        SdpValueMapper.Result value = serviceResult(result);
        if (value != null) {
            return value.raw;
        }
        if (result != SELECT_RESULT) {
            return new byte[0];
        }
        byte[] raw = new byte[22];
        raw[3] = 1;
        raw[4] = (byte)(selectFirstUuid >> 8);
        raw[5] = (byte)selectFirstUuid;
        raw[6] = 0x01;
        raw[7] = 0x00;
        raw[8] = 0x00;
        raw[9] = 0x03;
        raw[10] = 7;
        raw[14] = 2;
        raw[15] = 0x11;
        raw[16] = 0x01;
        raw[17] = 0x01;
        raw[18] = 0x00;
        raw[19] = 0x00;
        raw[20] = 0x03;
        raw[21] = 8;
        return raw;
    }

    public static int serviceRecordCount0(int result) {
        SdpValueMapper.Result value = serviceResult(result);
        if (value != null) {
            return value.records.length;
        }
        return result == SELECT_RESULT ? 1 : 0;
    }

    public static int serviceRecordHandle0(int result, int record) {
        SdpValueMapper.Result value = serviceResult(result);
        if (value != null) {
            return value.records[record].handle;
        }
        return result == SELECT_RESULT ? selectRecord + 1 : 0;
    }

    public static boolean serviceRecordHandlePresent0(int result, int record) {
        SdpValueMapper.Result value = serviceResult(result);
        if (value != null) {
            return value.records[record].handlePresent;
        }
        return result == SELECT_RESULT && record == 0;
    }

    public static int serviceRecordAttrStart0(int result, int record) {
        SdpValueMapper.Result value = serviceResult(result);
        return value == null ? 0 : value.records[record].attrStart;
    }

    public static int serviceRecordAttrCount0(int result, int record) {
        SdpValueMapper.Result value = serviceResult(result);
        if (value != null) {
            return value.records[record].attrCount;
        }
        return result == SELECT_RESULT && record == 0 ? 3 : 0;
    }

    public static byte[] serviceRecordLanguage0(int result, int record) {
        SdpValueMapper.Result value = serviceResult(result);
        return value == null ? null : value.records[record].language;
    }

    public static int serviceAttrCount0(int result) {
        SdpValueMapper.Result value = serviceResult(result);
        if (value != null) {
            return value.attrs.length;
        }
        return result == SELECT_RESULT ? 3 : 0;
    }

    public static int serviceAttrId0(int result, int attr) {
        SdpValueMapper.Result value = serviceResult(result);
        if (value != null) {
            return value.attrs[attr].id;
        }
        return result == SELECT_RESULT ?
                SELECT_ATTR_IDS[selectRecord * 3 + attr] : 0;
    }

    public static int serviceAttrValueIndex0(int result, int attr) {
        SdpValueMapper.Result value = serviceResult(result);
        if (value != null) {
            return value.attrs[attr].valueIndex;
        }
        return result == SELECT_RESULT ?
                SELECT_ATTR_VALUES[selectRecord * 3 + attr] -
                        selectRecord * 9 : 0;
    }

    public static int serviceValueCount0(int result) {
        SdpValueMapper.Result value = serviceResult(result);
        if (value != null) {
            return value.values.length;
        }
        return result == SELECT_RESULT ? SELECT_TYPE.length / 2 : 0;
    }

    public static int serviceValueType0(int result, int value) {
        SdpValueMapper.Result resultValue = serviceResult(result);
        if (resultValue != null) {
            return resultValue.values[value].type;
        }
        int index = selectIndex(value);

        return result == SELECT_RESULT && selectValue(index) ?
                SELECT_TYPE[index] : 0;
    }

    public static int serviceValueSize0(int result, int value) {
        SdpValueMapper.Result resultValue = serviceResult(result);
        if (resultValue != null) {
            return resultValue.values[value].sizeIndex;
        }
        int index = selectIndex(value);

        return result == SELECT_RESULT && selectValue(index) ?
                SELECT_SIZE[index] : 0;
    }

    public static boolean serviceValueBoolean0(int result, int value) {
        SdpValueMapper.Result resultValue = serviceResult(result);
        return resultValue != null && resultValue.values[value].booleanValue;
    }

    public static boolean serviceValueIntegerValid0(int result, int value) {
        SdpValueMapper.Result resultValue = serviceResult(result);
        if (resultValue != null) {
            return resultValue.values[value].integerValid;
        }
        int index = selectIndex(value);

        return result == SELECT_RESULT && selectValue(index) &&
                SELECT_TYPE[index] == 1;
    }

    public static long serviceValueInteger0(int result, int value) {
        SdpValueMapper.Result resultValue = serviceResult(result);
        if (resultValue != null) {
            return resultValue.values[value].integer;
        }
        int index = selectIndex(value);

        if (result != SELECT_RESULT || !selectValue(index) ||
                SELECT_TYPE[index] != 1) {
            return 0;
        }
        return value == 0 ? selectRecord + 1 : 7 + selectRecord;
    }

    public static int serviceValueOffset0(int result, int value) {
        SdpValueMapper.Result resultValue = serviceResult(result);
        if (resultValue != null) {
            return resultValue.values[value].offset;
        }
        int index = selectIndex(value);

        return result == SELECT_RESULT && selectValue(index) ?
                SELECT_OFFSET[index] : 0;
    }

    public static int serviceValueLength0(int result, int value) {
        SdpValueMapper.Result resultValue = serviceResult(result);
        if (resultValue != null) {
            return resultValue.values[value].length;
        }
        int index = selectIndex(value);

        return result == SELECT_RESULT && selectValue(index) ?
                SELECT_LENGTH[index] : 0;
    }

    public static int serviceValueFirstChild0(int result, int value) {
        SdpValueMapper.Result resultValue = serviceResult(result);
        if (resultValue != null) {
            return resultValue.values[value].firstChild;
        }
        int index = selectIndex(value);
        int child = index >= 0 && selectValue(index) ?
                SELECT_CHILD[index] : 0xFFFF;

        return result == SELECT_RESULT && child != 0xFFFF ?
                child - selectRecord * 9 : 0xFFFF;
    }

    public static int serviceValueChildCount0(int result, int value) {
        SdpValueMapper.Result resultValue = serviceResult(result);
        if (resultValue != null) {
            return resultValue.values[value].childCount;
        }
        int index = selectIndex(value);

        return result == SELECT_RESULT && selectValue(index) ?
                SELECT_COUNT[index] : 0;
    }

    public static int serviceValueNextSibling0(int result, int value) {
        SdpValueMapper.Result resultValue = serviceResult(result);
        if (resultValue != null) {
            return resultValue.values[value].nextSibling;
        }
        int index = selectIndex(value);
        int next = index >= 0 && selectValue(index) ?
                SELECT_NEXT[index] : 0xFFFF;

        return result == SELECT_RESULT && next != 0xFFFF ?
                next - selectRecord * 9 : 0xFFFF;
    }

    public static boolean serviceResultFree0(int result) {
        if (serviceResult(result) != null) {
            results[result] = null;
            return true;
        }
        if (result == SELECT_RESULT) {
            selectFreeCalls++;
        }
        return true;
    }

    public static void initEvent0(Event event) {
    }

    public static boolean nextEvent0(Event event) {
        synchronized (events) {
            while (events.isEmpty() && (inquiryActive || serviceActive)) {
                try {
                    events.wait();
                } catch (InterruptedException ignored) {
                }
            }
            if (events.isEmpty()) {
                return false;
            }
            Event next = (Event) events.elementAt(0);
            events.removeElementAt(0);
            event.type = next.type;
            event.address = next.address;
            event.deviceClass = next.deviceClass;
            event.result = next.result;
            event.transID = next.transID;
            event.recordCount = next.recordCount;
            event.resultHandle = next.resultHandle;
            return true;
        }
    }

    public static void device(String address, int deviceClass) {
        synchronized (events) {
            Event event = new Event();
            event.type = EVENT_DEVICE;
            event.address = address;
            event.deviceClass = deviceClass;
            events.addElement(event);
            events.notifyAll();
        }
    }

    public static void complete(int result) {
        synchronized (events) {
            Event event = new Event();
            event.type = EVENT_COMPLETED;
            event.result = result;
            events.addElement(event);
            inquiryActive = false;
            events.notifyAll();
        }
    }

    public static void serviceRecords(int transID, int resultHandle) {
        synchronized (events) {
            Event event = new Event();
            event.type = EVENT_SERVICE_RECORDS;
            event.transID = transID;
            event.resultHandle = resultHandle;
            events.addElement(event);
            events.notifyAll();
        }
    }

    public static void serviceCompleted(int transID, int code) {
        synchronized (events) {
            Event event = new Event();
            event.type = EVENT_SERVICE_COMPLETED;
            event.transID = transID;
            event.result = code;
            events.addElement(event);
            serviceActive = false;
            events.notifyAll();
        }
    }

    public static void setPowered(boolean powered) {
        poweredOn = powered;
    }

    public static int starts() {
        synchronized (events) {
            return starts;
        }
    }
}
