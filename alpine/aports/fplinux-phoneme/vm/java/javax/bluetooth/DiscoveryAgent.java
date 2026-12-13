// SPDX-License-Identifier: GPL-2.0-only
package javax.bluetooth;

import java.util.Enumeration;
import org.fplinux.phoneme.bluetooth.Bluetooth;
import org.fplinux.phoneme.bluetooth.sdp.remote.NativeSdpBackend;
import org.fplinux.phoneme.bluetooth.sdp.remote.SdpValueMapper;

/**
 * Device inquiry and service discovery through BlueZ.
 *
 * <p>One short-lived Java event thread consumes inquiry and SDP events from
 * the single native poller. A synchronous selectService()/populateRecord()
 * path uses the separate native SDP slot and never runs a second poller or
 * timer.</p>
 */
public class DiscoveryAgent {
    public static final int NOT_DISCOVERABLE = 0;
    public static final int GIAC = 0x9E8B33;
    public static final int LIAC = 0x9E8B00;
    public static final int CACHED = 0x00;
    public static final int PREKNOWN = 0x01;

    static final int LAST_ACCESS_CODE = 0x9E8B3F;
    private static final int LAST_ATTRIBUTE_ID = 0xFFFF;
    private static final int SD_ATTR_MAX = 59;
    private static final int MAX_SEARCH_UUIDS = 12;
    private static final int[] SEARCH_DEFAULTS = {
        0x0000, 0x0001, 0x0002, 0x0003, 0x0004
    };
    private static final int[] SELECT_ATTRS = {
        0x0000, 0x0001, 0x0004
    };
    private static int nextTransaction;

    private DiscoveryListener inquiryListener;
    private boolean inquiryActive;
    private Thread eventThread;
    private boolean discoveryOwner;

    private DiscoveryListener serviceListener;
    private RemoteDevice serviceDevice;
    private boolean serviceActive;
    private int serviceTransID;
    private boolean serviceBuildFailed;

    DiscoveryAgent() {
    }

    /** Previously discovered devices; BlueZ has no preknown list. */
    public RemoteDevice[] retrieveDevices(int option) {
        if (option != CACHED && option != PREKNOWN) {
            throw new IllegalArgumentException("device list option");
        }
        String[] addresses = Bluetooth.retrieve0(option);
        if (addresses == null || addresses.length == 0) {
            return null;
        }
        RemoteDevice[] devices = new RemoteDevice[addresses.length];
        for (int i = 0; i < addresses.length; i++) {
            devices[i] = new RemoteDevice(addresses[i]);
        }
        return devices;
    }

    public boolean startInquiry(int accessCode, DiscoveryListener listener)
            throws BluetoothStateException {
        if (listener == null) {
            throw new NullPointerException("listener");
        }
        if (accessCode < LIAC || accessCode > LAST_ACCESS_CODE) {
            throw new IllegalArgumentException("inquiry access code");
        }
        // BlueZ exposes a single inquiry scan and no per-IAC selection.
        if (accessCode != GIAC) {
            return false;
        }
        synchronized (this) {
            if (inquiryActive || discoveryOwner) {
                throw new BluetoothStateException(
                        "another discovery operation is active");
            }
            if (!Bluetooth.startInquiry0()) {
                return false;
            }
            inquiryListener = listener;
            inquiryActive = true;
            try {
                ensureDispatcher();
            } catch (RuntimeException failure) {
                rollbackInquiryStart();
                throw failure;
            } catch (Error failure) {
                rollbackInquiryStart();
                throw failure;
            }
            return true;
        }
    }

    private void rollbackInquiryStart() {
        try {
            Bluetooth.abandonInquiry0();
        } catch (Throwable ignored) {
        }
        inquiryListener = null;
        inquiryActive = false;
    }

    public boolean cancelInquiry(DiscoveryListener listener) {
        if (listener == null) {
            throw new NullPointerException("listener");
        }
        synchronized (this) {
            if (!inquiryActive || inquiryListener != listener) {
                return false;
            }
            return Bluetooth.cancelInquiry0();
        }
    }

    private synchronized DiscoveryListener currentListener() {
        return inquiryActive ? inquiryListener : null;
    }

    /** Starts the one event consumer used by inquiry and SDP callbacks. */
    private synchronized void ensureDispatcher() {
        if (eventThread != null) {
            return;
        }
        final Bluetooth.Event event = new Bluetooth.Event();
        Bluetooth.initEvent0(event);
        Thread thread = new Thread(new Runnable() {
            public void run() {
                dispatchEvents(event);
            }
        });
        eventThread = thread;
        try {
            thread.start();
        } catch (RuntimeException failure) {
            eventThread = null;
            throw failure;
        } catch (Error failure) {
            eventThread = null;
            throw failure;
        }
    }

    private void dispatchEvents(Bluetooth.Event event) {
        Thread owner = Thread.currentThread();
        try {
            for (;;) {
                if (!Bluetooth.nextEvent0(event)) {
                    synchronized (this) {
                        if (!inquiryActive && !serviceActive) {
                            if (eventThread == owner) {
                                eventThread = null;
                            }
                            notifyAll();
                            return;
                        }
                    }
                    // A new operation registered while nextEvent0 was
                    // returning false. Recheck under the same monitor and
                    // keep this dispatcher instead of stranding its events.
                    Thread.yield();
                    continue;
                }
                if (event.type == Bluetooth.EVENT_DEVICE) {
                    dispatchDevice(event);
                } else if (event.type == Bluetooth.EVENT_COMPLETED) {
                    dispatchInquiryCompleted(event);
                } else if (event.type == Bluetooth.EVENT_SERVICE_RECORDS) {
                    dispatchServiceRecords(event);
                } else if (event.type == Bluetooth.EVENT_SERVICE_COMPLETED) {
                    dispatchServiceCompleted(event);
                }
            }
        } catch (Throwable failure) {
            try {
                Bluetooth.abandonInquiry0();
            } catch (Throwable ignored) {
            }
            synchronized (this) {
                if (serviceActive) {
                    try {
                        Bluetooth.serviceCancel0(serviceTransID);
                    } catch (Throwable ignored) {
                    }
                }
            }
        } finally {
            synchronized (this) {
                if (eventThread == owner) {
                    eventThread = null;
                }
                notifyAll();
            }
        }
    }

    private void dispatchDevice(Bluetooth.Event event) {
        DiscoveryListener current = currentListener();
        if (current == null) {
            return;
        }
        try {
            current.deviceDiscovered(new RemoteDevice(event.address),
                    new DeviceClass(event.deviceClass));
        } catch (Throwable ignored) {
            // A failing callback must not stop the inquiry.
        }
    }

    private void dispatchInquiryCompleted(Bluetooth.Event event) {
        DiscoveryListener finished = null;
        synchronized (this) {
            if (inquiryActive) {
                finished = inquiryListener;
                inquiryActive = false;
                inquiryListener = null;
            }
        }
        if (finished != null) {
            try {
                finished.inquiryCompleted(event.result);
            } catch (Throwable ignored) {
                // The next inquiry must still be possible.
            }
        }
    }

    private void dispatchServiceRecords(Bluetooth.Event event) {
        int transID = event.transID;
        RemoteDevice device;
        DiscoveryListener listener;
        synchronized (this) {
            if (!serviceActive || serviceTransID != transID) {
                Bluetooth.serviceResultFree0(event.resultHandle);
                return;
            }
            device = serviceDevice;
            listener = serviceListener;
        }
        ServiceRecord[] records;
        try {
            SdpValueMapper.Result result =
                    NativeSdpBackend.result(event.resultHandle);
            int count = Bluetooth.serviceRecordCount0(event.resultHandle);
            records = new ServiceRecord[count];
            for (int i = 0; i < count; i++) {
                records[i] = NativeSdpBackend.searchRecord(device, result, i);
            }
        } catch (Throwable failure) {
            serviceBuildFailed = true;
            Bluetooth.serviceResultFree0(event.resultHandle);
            return;
        }
        Bluetooth.serviceResultFree0(event.resultHandle);
        synchronized (this) {
            if (!serviceActive || serviceTransID != transID) {
                return;
            }
            listener = serviceListener;
        }
        if (listener != null) {
            try {
                listener.servicesDiscovered(transID, records);
            } catch (Throwable ignored) {
                // One failing callback must not consume the terminal event.
            }
        }
    }

    private void dispatchServiceCompleted(Bluetooth.Event event) {
        int transID = event.transID;
        DiscoveryListener listener = null;
        boolean failed;
        synchronized (this) {
            if (!serviceActive || serviceTransID != transID) {
                return;
            }
            listener = serviceListener;
            failed = serviceBuildFailed;
            serviceActive = false;
            serviceListener = null;
            serviceDevice = null;
            serviceBuildFailed = false;
        }
        if (listener != null) {
            int code = failed ? DiscoveryListener.SERVICE_SEARCH_ERROR :
                    event.result;
            try {
                listener.serviceSearchCompleted(transID, code);
            } catch (Throwable ignored) {
                // A failing callback must not strand the next search.
            }
        }
    }

    public int searchServices(int[] attrSet, UUID[] uuidSet, RemoteDevice btDev,
                              DiscoveryListener discListener)
            throws BluetoothStateException {
        if (uuidSet == null || btDev == null || discListener == null) {
            throw new NullPointerException("search argument");
        }
        if (uuidSet.length == 0) {
            throw new IllegalArgumentException("no service UUID");
        }
        if (uuidSet.length > MAX_SEARCH_UUIDS) {
            throw new BluetoothStateException("too many service UUIDs");
        }
        for (int i = 0; i < uuidSet.length; i++) {
            if (uuidSet[i] == null) {
                throw new NullPointerException("service UUID");
            }
            for (int j = 0; j < i; j++) {
                if (uuidSet[i].equals(uuidSet[j])) {
                    throw new IllegalArgumentException("duplicate service UUID");
                }
            }
        }
        int[] attrs = combinedAttributes(attrSet);
        byte[][] uuids = new byte[uuidSet.length][];
        for (int i = 0; i < uuidSet.length; i++) {
            uuids[i] = uuidSet[i].toWireBytes();
        }
        synchronized (this) {
            if (serviceActive || discoveryOwner) {
                throw new BluetoothStateException(
                        "another discovery operation is active");
            }
            int transID = nextTransactionID();
            serviceListener = discListener;
            serviceDevice = btDev;
            serviceTransID = transID;
            serviceActive = true;
            serviceBuildFailed = false;
            int status;
            try {
                status = Bluetooth.serviceSearch0(
                        btDev.getBluetoothAddress(), uuids, attrs, transID);
            } catch (RuntimeException failure) {
                clearServiceSearch();
                throw failure;
            } catch (Error failure) {
                clearServiceSearch();
                throw failure;
            }
            if (status != Bluetooth.SERVICE_OK) {
                clearServiceSearch();
                throw serviceFailure(status);
            }
            try {
                ensureDispatcher();
            } catch (RuntimeException failure) {
                Bluetooth.serviceCancel0(transID);
                clearServiceSearch();
                throw failure;
            } catch (Error failure) {
                Bluetooth.serviceCancel0(transID);
                clearServiceSearch();
                throw failure;
            }
            return transID;
        }
    }

    private void clearServiceSearch() {
        serviceActive = false;
        serviceListener = null;
        serviceDevice = null;
        serviceBuildFailed = false;
    }

    private static int[] combinedAttributes(int[] attrSet) {
        if (attrSet != null && attrSet.length == 0) {
            throw new IllegalArgumentException("no attribute IDs");
        }
        int userCount = attrSet == null ? 0 : attrSet.length;
        if (userCount > SD_ATTR_MAX) {
            throw new IllegalArgumentException("too many attribute IDs");
        }
        if (attrSet != null) {
            for (int i = 0; i < attrSet.length; i++) {
                if (attrSet[i] < 0 || attrSet[i] > LAST_ATTRIBUTE_ID) {
                    throw new IllegalArgumentException("attribute ID");
                }
                for (int j = 0; j < i; j++) {
                    if (attrSet[i] == attrSet[j]) {
                        throw new IllegalArgumentException(
                                "duplicate attribute ID");
                    }
                }
            }
        }
        int[] combined = new int[SEARCH_DEFAULTS.length + userCount];
        int count = 0;
        for (int i = 0; i < SEARCH_DEFAULTS.length; i++) {
            combined[count++] = SEARCH_DEFAULTS[i];
        }
        for (int i = 0; i < userCount; i++) {
            if (!contains(combined, count, attrSet[i])) {
                combined[count++] = attrSet[i];
            }
        }
        for (int i = 1; i < count; i++) {
            int value = combined[i];
            int j = i - 1;
            while (j >= 0 && combined[j] > value) {
                combined[j + 1] = combined[j];
                j--;
            }
            combined[j + 1] = value;
        }
        int[] result = new int[count];
        System.arraycopy(combined, 0, result, 0, count);
        return result;
    }

    private static boolean contains(int[] values, int count, int wanted) {
        for (int i = 0; i < count; i++) {
            if (values[i] == wanted) {
                return true;
            }
        }
        return false;
    }

    private static synchronized int nextTransactionID() {
        nextTransaction++;
        if (nextTransaction <= 0) {
            nextTransaction = 1;
        }
        return nextTransaction;
    }

    private static BluetoothStateException serviceFailure(int status) {
        if (status == Bluetooth.SERVICE_BUSY) {
            return new BluetoothStateException("SDP transaction limit reached");
        }
        if (status == Bluetooth.SERVICE_RADIO) {
            return new BluetoothStateException("Bluetooth is unavailable");
        }
        if (status == Bluetooth.SERVICE_NOMEM) {
            return new BluetoothStateException("SDP state unavailable");
        }
        return new BluetoothStateException("service search could not start");
    }

    public boolean cancelServiceSearch(int transID) {
        if (transID <= 0) {
            return false;
        }
        synchronized (this) {
            if (!serviceActive || serviceTransID != transID) {
                return false;
            }
        }
        return Bluetooth.serviceCancel0(transID);
    }

    public String selectService(UUID uuid, int security, boolean master)
            throws BluetoothStateException {
        if (uuid == null) {
            throw new NullPointerException("service UUID");
        }
        if (security < ServiceRecord.NOAUTHENTICATE_NOENCRYPT ||
                security > ServiceRecord.AUTHENTICATE_ENCRYPT) {
            throw new IllegalArgumentException("security level");
        }
        if (master) {
            throw new BluetoothStateException(
                    "master role is not supported by the current transport");
        }
        synchronized (NativeSdpBackend.LOCK) {
            synchronized (this) {
                long deadline = System.currentTimeMillis() + 500;
                while (eventThread != null && !serviceActive &&
                        !inquiryActive) {
                    long remaining = deadline - System.currentTimeMillis();
                    if (remaining <= 0) {
                        break;
                    }
                    try {
                        wait(remaining);
                    } catch (InterruptedException ignored) {
                    }
                }
                if (serviceActive || inquiryActive || eventThread != null ||
                        discoveryOwner) {
                    throw new BluetoothStateException(
                            "another discovery operation is active");
                }
            }
            String url = selectCached(uuid, security);
            if (url != null) {
                return url;
            }
            return selectDiscovered(uuid, security);
        }
    }

    private String selectCached(UUID uuid, int security)
            throws BluetoothStateException {
        RemoteDevice[] devices = retrieveDevices(CACHED);
        if (devices == null) {
            return null;
        }
        for (int i = 0; i < devices.length; i++) {
            String url = selectDevice(devices[i], uuid, security);
            if (url != null) {
                return url;
            }
        }
        return null;
    }

    private String selectDiscovered(UUID uuid, int security)
            throws BluetoothStateException {
        synchronized (this) {
            if (discoveryOwner || inquiryActive || serviceActive ||
                    eventThread != null) {
                throw new BluetoothStateException(
                        "another discovery operation is active");
            }
            // Reserve the native inquiry session before startInquiry0() can
            // yield in its adapter/filter/discovery start phases.
            discoveryOwner = true;
        }
        try {
            if (!Bluetooth.startInquiry0()) {
                throw new BluetoothStateException("inquiry could not start");
            }
            Bluetooth.Event event = new Bluetooth.Event();
            Bluetooth.initEvent0(event);
            while (Bluetooth.nextEvent0(event)) {
                if (event.type == Bluetooth.EVENT_DEVICE) {
                    String url = selectDevice(
                            new RemoteDevice(event.address), uuid, security);
                    if (url != null) {
                        Bluetooth.abandonInquiry0();
                        return url;
                    }
                } else if (event.type == Bluetooth.EVENT_COMPLETED) {
                    return null;
                }
            }
            return null;
        } catch (BluetoothStateException failure) {
            abandonOwnedInquiry();
            throw failure;
        } catch (RuntimeException failure) {
            abandonOwnedInquiry();
            throw failure;
        } catch (Error failure) {
            abandonOwnedInquiry();
            throw failure;
        } finally {
            synchronized (this) {
                discoveryOwner = false;
                notifyAll();
            }
        }
    }

    private static void abandonOwnedInquiry() {
        try {
            Bluetooth.abandonInquiry0();
        } catch (Throwable ignored) {
        }
    }

    private String selectDevice(RemoteDevice device, UUID uuid, int security)
            throws BluetoothStateException {
        byte[][] uuids = new byte[][] { uuid.toWireBytes() };
        int handle = Bluetooth.serviceSelectSync0(
                device.getBluetoothAddress(), uuids, SELECT_ATTRS);
        checkSelectStatus(handle);
        if (handle <= 0) {
            return null;
        }
        try {
            for (;;) {
                int count = Bluetooth.serviceRecordCount0(handle);
                if (count > 0) {
                    SdpValueMapper.Result result =
                            NativeSdpBackend.result(handle);
                    ServiceRecord record = NativeSdpBackend.searchRecord(
                            device, result, 0);
                    String url = selectUrl(record, uuid, security);
                    if (url != null) {
                        return url;
                    }
                }
                int next = Bluetooth.serviceSelectContinue0(handle);
                if (next == Bluetooth.SERVICE_NOT_FOUND) {
                    return null;
                }
                checkSelectStatus(next);
                if (next <= 0) {
                    return null;
                }
            }
        } finally {
            Bluetooth.serviceResultFree0(handle);
        }
    }

    private static void checkSelectStatus(int status)
            throws BluetoothStateException {
        if (status == Bluetooth.SERVICE_BUSY) {
            throw new BluetoothStateException("SDP transaction limit reached");
        }
        if (status == Bluetooth.SERVICE_RADIO) {
            throw new BluetoothStateException("Bluetooth is unavailable");
        }
        if (status == Bluetooth.SERVICE_NOMEM) {
            throw new OutOfMemoryError("SDP state unavailable");
        }
    }

    /**
     * One record's contribution to selectService(). Kept package-private so
     * the URL-selection rule can be checked without a live SDP transaction;
     * selectService() calls this exact method.
     */
    static String selectUrl(ServiceRecord record, UUID uuid, int security) {
        if (!containsServiceClass(record.getAttributeValue(0x0001), uuid)) {
            return null;
        }
        return record.getConnectionURL(security, false);
    }

    private static boolean containsServiceClass(DataElement list, UUID uuid) {
        if (list == null || list.getDataType() != DataElement.DATSEQ) {
            return false;
        }
        Enumeration values = (Enumeration) list.getValue();
        while (values.hasMoreElements()) {
            Object value = values.nextElement();
            if (value instanceof DataElement &&
                    ((DataElement) value).getDataType() == DataElement.UUID &&
                    uuid.equals(((DataElement) value).getValue())) {
                return true;
            }
        }
        return false;
    }
}
