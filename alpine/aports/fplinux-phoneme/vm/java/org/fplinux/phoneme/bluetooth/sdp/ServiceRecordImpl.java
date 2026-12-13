// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth.sdp;

import java.io.IOException;
import java.util.Enumeration;
import java.util.Hashtable;
import javax.bluetooth.DataElement;
import javax.bluetooth.RemoteDevice;
import javax.bluetooth.ServiceRecord;

/**
 * Concrete local/remote ServiceRecord model.
 *
 * <p>A local record has no host device and is mutable through
 * setAttributeValue() and setDeviceServiceClasses().  A remote record carries
 * the device that populated it, is immutable through those two methods, and
 * can obtain more attributes only from its specific-record backend.  The
 * ServiceRecordHandle attribute (0x0000) is stored as part of the attribute
 * set but is never application-writable; it is assigned once by the local
 * SDP owner or supplied with a remote record.</p>
 *
 * <p>This class intentionally contains no SDP packet code, no socket code and
 * no native calls.  populateRecord() delegates to
 * {@link SpecificRecordBackend}; a record without a backend reports the
 * failure as IOException rather than pretending that retrieval succeeded.</p>
 */
public final class ServiceRecordImpl implements ServiceRecord {
    public static final int DEFAULT_MAX_RETRIEVABLE_ATTRIBUTES = 0xFFFF;

    private static final int MAX_ATTRIBUTE_ID = 0xFFFF;
    private static final int SERVICE_RECORD_HANDLE = 0x0000;
    private static final int PROTOCOL_DESCRIPTOR_LIST = 0x0004;
    private static final long MAX_HANDLE = 0xFFFFFFFFL;

    private final boolean local;
    private final RemoteDevice host;
    private final String localAddress;
    private final SpecificRecordBackend backend;
    private final int maxRetrievableAttributes;
    private final Hashtable attributes = new Hashtable();

    private long handle;
    private int deviceServiceClasses;

    private ServiceRecordImpl(String localAddress, RemoteDevice host,
            long handle, SpecificRecordBackend backend,
            int maxRetrievableAttributes) {
        this.local = host == null;
        this.localAddress = localAddress;
        this.host = host;
        this.backend = backend;
        if (maxRetrievableAttributes <= 0) {
            throw new IllegalArgumentException("attribute retrieval limit");
        }
        this.maxRetrievableAttributes = maxRetrievableAttributes > MAX_ATTRIBUTE_ID
                ? MAX_ATTRIBUTE_ID : maxRetrievableAttributes;
        if (handle < -1 || handle > MAX_HANDLE) {
            throw new IllegalArgumentException("service record handle");
        }
        if (this.local && handle < 0) {
            this.handle = -1;
        } else {
            this.handle = handle;
            storeHandle(handle);
        }
    }

    public static ServiceRecordImpl createLocal(String localAddress) {
        return createLocal(localAddress, -1,
                DEFAULT_MAX_RETRIEVABLE_ATTRIBUTES);
    }

    public static ServiceRecordImpl createLocal(String localAddress,
            long handle) {
        return createLocal(localAddress, handle,
                DEFAULT_MAX_RETRIEVABLE_ATTRIBUTES);
    }

    public static ServiceRecordImpl createLocal(String localAddress,
            long handle, int maxRetrievableAttributes) {
        return new ServiceRecordImpl(normalizeAddress(localAddress), null,
                handle, null, maxRetrievableAttributes);
    }

    public static ServiceRecordImpl createRemote(RemoteDevice host,
            long handle, SpecificRecordBackend backend) {
        return createRemote(host, handle, backend,
                DEFAULT_MAX_RETRIEVABLE_ATTRIBUTES);
    }

    public static ServiceRecordImpl createRemote(RemoteDevice host,
            long handle, SpecificRecordBackend backend,
            int maxRetrievableAttributes) {
        if (host == null) {
            throw new NullPointerException("host device");
        }
        if (handle < 0 || handle > MAX_HANDLE) {
            throw new IllegalArgumentException("service record handle");
        }
        return new ServiceRecordImpl(null, host, handle, backend,
                maxRetrievableAttributes);
    }

    public DataElement getAttributeValue(int attrID) {
        checkAttributeID(attrID);
        synchronized (this) {
            return (DataElement) attributes.get(new Integer(attrID));
        }
    }

    public RemoteDevice getHostDevice() {
        return host;
    }

    public int[] getAttributeIDs() {
        synchronized (this) {
            int[] ids = new int[attributes.size()];
            Enumeration keys = attributes.keys();
            int index = 0;
            while (keys.hasMoreElements()) {
                ids[index++] = ((Integer) keys.nextElement()).intValue();
            }
            return ids;
        }
    }

    public boolean populateRecord(int[] attrIDs) throws IOException {
        if (local) {
            throw new RuntimeException("local service record");
        }
        if (attrIDs == null) {
            throw new NullPointerException("attribute IDs");
        }
        if (attrIDs.length == 0) {
            throw new IllegalArgumentException("no attribute IDs");
        }
        if (attrIDs.length > maxRetrievableAttributes) {
            throw new IllegalArgumentException("too many attribute IDs");
        }
        for (int i = 0; i < attrIDs.length; i++) {
            checkAttributeID(attrIDs[i]);
        }
        int[] requested = IntArray.sortedCopy(attrIDs);
        if (IntArray.hasDuplicate(requested)) {
            throw new IllegalArgumentException("duplicate attribute ID");
        }

        SpecificRecordBackend source = backend;
        long recordHandle;
        synchronized (this) {
            recordHandle = handle;
        }
        if (source == null) {
            throw new IOException("no specific-record backend");
        }
        if (recordHandle < 0) {
            throw new IOException("record handle is unknown");
        }

        RemoteAttributes result = source.fetch(host, recordHandle, requested);
        if (result == null || result.size() == 0) {
            return false;
        }

        // Validate the complete response before merging anything so that a
        // malformed identity cannot leave a partial update behind.
        int usable = 0;
        for (int i = 0; i < result.size(); i++) {
            int id = result.getAttributeID(i);
            if (!IntArray.contains(requested, id)) {
                continue;
            }
            DataElement value = result.getValue(i);
            if (value == null) {
                continue;
            }
            if (id == SERVICE_RECORD_HANDLE && !isSameHandle(value, recordHandle)) {
                throw new IOException("remote record handle mismatch");
            }
            usable++;
        }
        if (usable == 0) {
            return false;
        }

        int[] updateIDs = new int[result.size()];
        DataElement[] updateValues = new DataElement[result.size()];
        int updates = 0;
        for (int i = 0; i < result.size(); i++) {
            int id = result.getAttributeID(i);
            if (id == SERVICE_RECORD_HANDLE
                    || !IntArray.contains(requested, id)) {
                continue;
            }
            DataElement value = result.getValue(i);
            if (value == null) {
                continue;
            }
            updateIDs[updates] = id;
            updateValues[updates] = DataElementCopy.copy(value);
            updates++;
        }
        synchronized (this) {
            for (int i = 0; i < updates; i++) {
                attributes.put(new Integer(updateIDs[i]), updateValues[i]);
            }
        }
        return true;
    }

    public String getConnectionURL(int requiredSecurity, boolean mustBeMaster) {
        String security = securitySuffix(requiredSecurity);
        ServiceEndpoint endpoint = getEndpoint();
        if (endpoint == null) {
            return null;
        }
        String address = local ? localAddress
                : host.getBluetoothAddress();
        if (address == null) {
            return null;
        }

        StringBuffer url = new StringBuffer();
        url.append(endpoint.getScheme()).append("://").append(address)
                .append(':');
        if (endpoint.getProtocol() == ServiceEndpoint.PROTOCOL_BTL2CAP) {
            appendPsm(url, endpoint.getL2capPsm());
        } else if (endpoint.getProtocol() == ServiceEndpoint.PROTOCOL_BTSPP
                || endpoint.getProtocol() == ServiceEndpoint.PROTOCOL_BTGOEP) {
            url.append(endpoint.getRfcommChannel());
        } else {
            return null;
        }
        url.append(security);
        url.append(";master=").append(mustBeMaster ? "true" : "false");
        return url.toString();
    }

    public void setDeviceServiceClasses(int classes) {
        if (!local) {
            throw new RuntimeException("remote service record");
        }
        if (!ServiceClassBits.isValid(classes)) {
            throw new IllegalArgumentException("device service classes");
        }
        synchronized (this) {
            deviceServiceClasses = classes;
        }
    }

    public boolean setAttributeValue(int attrID, DataElement attrValue) {
        if (!local) {
            throw new RuntimeException("remote service record");
        }
        checkAttributeID(attrID);
        if (attrID == SERVICE_RECORD_HANDLE) {
            throw new IllegalArgumentException("service record handle is fixed");
        }
        synchronized (this) {
            Integer key = new Integer(attrID);
            if (attrValue == null) {
                return attributes.remove(key) != null;
            }
            attributes.put(key, attrValue);
            return true;
        }
    }

    /** The fixed SDP handle, or -1 before a local record is registered. */
    public long getHandle() {
        synchronized (this) {
            return handle;
        }
    }

    /**
     * Assigns the local SDP handle once.  A second, different assignment is
     * rejected so that the identity stored in attribute 0x0000 cannot change.
     */
    public void assignHandle(long value) {
        if (!local) {
            throw new IllegalStateException("remote service record");
        }
        if (value < 0 || value > MAX_HANDLE) {
            throw new IllegalArgumentException("service record handle");
        }
        synchronized (this) {
            if (handle >= 0) {
                if (handle == value) {
                    return;
                }
                throw new IllegalStateException("service record handle already assigned");
            }
            handle = value;
            storeHandle(value);
        }
    }

    public int getDeviceServiceClasses() {
        synchronized (this) {
            return deviceServiceClasses;
        }
    }

    /**
     * Stores attributes obtained from a search or from another complete
     * response, without weakening the public mutability rules.
     *
     * <p>This is an internal construction/loading operation.  Values are deep
     * copied, null values are ignored, and attribute 0x0000 may only confirm
     * the already known handle.  The method is useful to the future
     * DiscoveryAgent when it turns a response into a remote record, and to
     * local record owners that seed a template before registration.</p>
     */
    public void loadAttributes(RemoteAttributes values) {
        if (values == null) {
            throw new NullPointerException("attribute values");
        }
        long recordHandle;
        synchronized (this) {
            recordHandle = handle;
        }
        for (int i = 0; i < values.size(); i++) {
            int id = values.getAttributeID(i);
            DataElement value = values.getValue(i);
            if (value == null || id != SERVICE_RECORD_HANDLE) {
                continue;
            }
            if (recordHandle < 0 || !isSameHandle(value, recordHandle)) {
                throw new IllegalArgumentException("service record handle mismatch");
            }
        }
        int[] updateIDs = new int[values.size()];
        DataElement[] updateValues = new DataElement[values.size()];
        int updates = 0;
        for (int i = 0; i < values.size(); i++) {
            int id = values.getAttributeID(i);
            DataElement value = values.getValue(i);
            if (value == null || id == SERVICE_RECORD_HANDLE) {
                continue;
            }
            updateIDs[updates] = id;
            updateValues[updates] = DataElementCopy.copy(value);
            updates++;
        }
        synchronized (this) {
            for (int i = 0; i < updates; i++) {
                attributes.put(new Integer(updateIDs[i]), updateValues[i]);
            }
        }
    }

    /** The typed endpoint of the current ProtocolDescriptorList, or null. */
    public ServiceEndpoint getEndpoint() {
        DataElement descriptor;
        synchronized (this) {
            descriptor = (DataElement) attributes.get(
                    new Integer(PROTOCOL_DESCRIPTOR_LIST));
        }
        return ServiceEndpoint.fromProtocolDescriptorList(descriptor);
    }

    private void storeHandle(long value) {
        attributes.put(new Integer(SERVICE_RECORD_HANDLE),
                new DataElement(DataElement.U_INT_4, value));
    }

    private static boolean isSameHandle(DataElement value, long handle) {
        return value.getDataType() == DataElement.U_INT_4
                && value.getLong() == handle;
    }

    private static void checkAttributeID(int attrID) {
        if (attrID < 0 || attrID > MAX_ATTRIBUTE_ID) {
            throw new IllegalArgumentException("attribute ID");
        }
    }

    private static String securitySuffix(int requiredSecurity) {
        switch (requiredSecurity) {
        case NOAUTHENTICATE_NOENCRYPT:
            return ";authenticate=false;encrypt=false";
        case AUTHENTICATE_NOENCRYPT:
            return ";authenticate=true;encrypt=false";
        case AUTHENTICATE_ENCRYPT:
            return ";authenticate=true;encrypt=true";
        default:
            throw new IllegalArgumentException("required security");
        }
    }

    private static void appendPsm(StringBuffer url, int psm) {
        StringBuffer hex = new StringBuffer(
                Integer.toHexString(psm).toUpperCase());
        while (hex.length() < 4) {
            hex.insert(0, '0');
        }
        url.append(hex);
    }

    private static String normalizeAddress(String address) {
        if (address == null) {
            throw new NullPointerException("local address");
        }
        if (address.length() != 12) {
            throw new IllegalArgumentException("local address length");
        }
        StringBuffer normalized = new StringBuffer(12);
        for (int i = 0; i < 12; i++) {
            char c = address.charAt(i);
            if (c >= '0' && c <= '9') {
                normalized.append(c);
            } else if (c >= 'A' && c <= 'F') {
                normalized.append(c);
            } else if (c >= 'a' && c <= 'f') {
                normalized.append((char) (c - 'a' + 'A'));
            } else {
                throw new IllegalArgumentException("local address digit");
            }
        }
        return normalized.toString();
    }
}
