// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.btl2cap;

import java.util.Enumeration;
import java.util.Hashtable;
import javax.bluetooth.DataElement;
import javax.bluetooth.RemoteDevice;
import javax.bluetooth.ServiceRecord;
import javax.bluetooth.UUID;
import org.fplinux.phoneme.bluetooth.LocalService;
import org.fplinux.phoneme.bluetooth.LocalServiceRecord;
import org.fplinux.phoneme.bluetooth.sdp.ServiceEndpoint;

/**
 * Local classic L2CAP service record.
 *
 * <p>The published ProtocolDescriptorList is exactly
 * {@code ((L2CAP, uint16 PSM))}.  It contains no RFCOMM and no SPP profile
 * descriptor, so the service is not advertised as an RFCOMM/SPP service.
 * Before publish and update the fixed ServiceClassIDList and L2CAP PSM are
 * validated; other well-formed attributes survive and are re-encoded under
 * the same handle.</p>
 */
final class L2capServiceRecord implements ServiceRecord, LocalServiceRecord {
    private static final int HANDLE = 0x0000;
    private static final int SERVICE_CLASS_ID_LIST = 0x0001;
    private static final int PROTOCOL_DESCRIPTOR_LIST = 0x0004;
    private static final int BROWSE_GROUP_LIST = 0x0005;
    private static final int SERVICE_NAME = 0x0100;
    private static final int MAX_ATTRIBUTE = 0xFFFF;

    private final String uuidText;
    private final int psm;
    private final String localAddress;
    private final Hashtable attributes = new Hashtable();
    private LocalService owner;
    private int serviceClasses;

    L2capServiceRecord(String uuidText, String name, int psm,
            String localAddress) {
        this.uuidText = uuidText;
        this.psm = psm;
        this.localAddress = localAddress;
        build(name);
    }

    void setOwner(LocalService value) {
        owner = value;
    }

    public LocalService serviceOwner() {
        return owner;
    }

    void setHandle(int value) {
        attributes.put(new Integer(HANDLE),
                new DataElement(DataElement.U_INT_4, value & 0xFFFFFFFFL));
    }

    String uuidText() {
        return uuidText;
    }

    int psm() {
        return psm;
    }

    Hashtable attributeTable() {
        Hashtable copy = new Hashtable();
        for (Enumeration keys = attributes.keys(); keys.hasMoreElements();) {
            Object key = keys.nextElement();
            copy.put(key, attributes.get(key));
        }
        return copy;
    }

    boolean validLocalRecord() {
        try {
            validateForUpdate();
            return true;
        } catch (IllegalArgumentException expected) {
            return false;
        }
    }

    /**
     * Checks the fixed local L2CAP parts required by the JSR-82 update rules:
     * ServiceClassIDList and ProtocolDescriptorList must exist, the L2CAP PSM
     * must be the one allocated by this listener, and no second
     * L2CAP/RFCOMM/OBEX layer may appear. Other legal attributes are left to
     * the caller and survive a normal update.
     *
     * <p>A local BlueZ record requires the outer ProtocolDescriptorList to be
     * a DATSEQ. The shared typed parser still accepts a remote DATALT, but a
     * local DATALT is rejected before the registry is touched. A legal upper
     * application protocol descriptor keeps the same meaning here.</p>
     */
    void validateForUpdate() {
        DataElement classes = getAttributeValue(SERVICE_CLASS_ID_LIST);
        if (!validClassList(classes)) {
            throw new IllegalArgumentException("ServiceClassIDList");
        }
        if (!validEndpoint(getAttributeValue(PROTOCOL_DESCRIPTOR_LIST))) {
            throw new IllegalArgumentException("ProtocolDescriptorList");
        }
    }

    private boolean validEndpoint(DataElement value) {
        if (value == null || value.getDataType() != DataElement.DATSEQ) {
            return false;
        }
        ServiceEndpoint endpoint =
                ServiceEndpoint.fromProtocolDescriptorList(value);
        return endpoint != null
                && endpoint.getProtocol() == ServiceEndpoint.PROTOCOL_BTL2CAP
                && endpoint.getL2capPsm() == psm;
    }

    private static boolean validClassList(DataElement value) {
        if (value == null || value.getDataType() != DataElement.DATSEQ
                || value.getSize() < 1) {
            return false;
        }
        Enumeration values = (Enumeration) value.getValue();
        while (values.hasMoreElements()) {
            Object item = values.nextElement();
            if (!(item instanceof DataElement)
                    || ((DataElement) item).getDataType() != DataElement.UUID) {
                return false;
            }
        }
        return true;
    }

    synchronized int getDeviceServiceClasses() {
        return serviceClasses;
    }

    private void build(String name) {
        attributes.clear();
        buildInto(attributes, name, -1);
    }

    private void buildInto(Hashtable target, String name, int recordHandle) {
        UUID serviceUuid = new UUID(uuidText, uuidText.length() <= 8);
        DataElement serviceClass = new DataElement(DataElement.DATSEQ);
        serviceClass.addElement(new DataElement(DataElement.UUID, serviceUuid));
        target.put(new Integer(SERVICE_CLASS_ID_LIST), serviceClass);

        DataElement l2cap = new DataElement(DataElement.DATSEQ);
        l2cap.addElement(new DataElement(DataElement.UUID, new UUID(0x0100L)));
        l2cap.addElement(new DataElement(DataElement.U_INT_2, psm));
        DataElement protocols = new DataElement(DataElement.DATSEQ);
        protocols.addElement(l2cap);
        target.put(new Integer(PROTOCOL_DESCRIPTOR_LIST), protocols);

        DataElement browse = new DataElement(DataElement.DATSEQ);
        browse.addElement(new DataElement(DataElement.UUID, new UUID(0x1002L)));
        target.put(new Integer(BROWSE_GROUP_LIST), browse);

        target.put(new Integer(SERVICE_NAME),
                new DataElement(DataElement.STRING, name));
        if (recordHandle >= 0) {
            target.put(new Integer(HANDLE), new DataElement(
                    DataElement.U_INT_4, recordHandle & 0xFFFFFFFFL));
        }
    }

    public DataElement getAttributeValue(int attrID) {
        checkAttribute(attrID);
        return (DataElement) attributes.get(new Integer(attrID));
    }

    public RemoteDevice getHostDevice() {
        return null;
    }

    public int[] getAttributeIDs() {
        int[] ids = new int[attributes.size()];
        int index = 0;
        for (Enumeration keys = attributes.keys(); keys.hasMoreElements();) {
            ids[index++] = ((Integer) keys.nextElement()).intValue();
        }
        return ids;
    }

    public boolean populateRecord(int[] attrIDs) {
        throw new RuntimeException("local service record");
    }

    public String getConnectionURL(int requiredSecurity, boolean mustBeMaster) {
        if (requiredSecurity < NOAUTHENTICATE_NOENCRYPT
                || requiredSecurity > AUTHENTICATE_ENCRYPT) {
            throw new IllegalArgumentException("security level");
        }
        if (!validAddress(localAddress)
                || !validEndpoint(getAttributeValue(
                        PROTOCOL_DESCRIPTOR_LIST))) {
            return null;
        }
        boolean authenticate = requiredSecurity != NOAUTHENTICATE_NOENCRYPT;
        boolean encrypt = requiredSecurity == AUTHENTICATE_ENCRYPT;
        StringBuffer url = new StringBuffer("btl2cap://");
        url.append(localAddress);
        url.append(':');
        appendPsm(url, psm);
        url.append(";authenticate=");
        url.append(authenticate ? "true" : "false");
        url.append(";encrypt=");
        url.append(encrypt ? "true" : "false");
        url.append(";master=");
        url.append(mustBeMaster ? "true" : "false");
        return url.toString();
    }

    public synchronized void setDeviceServiceClasses(int classes) {
        if (classes == 0 || (classes & ~0x00FF0000) != 0
                || (classes & 0x00002000) != 0) {
            throw new IllegalArgumentException("device service classes");
        }
        serviceClasses = classes;
    }

    public boolean setAttributeValue(int attrID, DataElement attrValue) {
        checkAttribute(attrID);
        if (attrID == HANDLE) {
            throw new IllegalArgumentException("service record handle");
        }
        Object key = new Integer(attrID);
        if (attrValue == null) {
            return attributes.remove(key) != null;
        }
        attributes.put(key, attrValue);
        return true;
    }

    private static boolean validAddress(String text) {
        if (text == null || text.length() != 12) {
            return false;
        }
        for (int i = 0; i < text.length(); i++) {
            char c = text.charAt(i);
            if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F')
                    || (c >= 'a' && c <= 'f'))) {
                return false;
            }
        }
        return true;
    }

    private static void appendPsm(StringBuffer url, int value) {
        String text = Integer.toHexString(value).toUpperCase();
        for (int i = text.length(); i < 4; i++) {
            url.append('0');
        }
        url.append(text);
    }

    private static void checkAttribute(int attrID) {
        if (attrID < 0 || attrID > MAX_ATTRIBUTE) {
            throw new IllegalArgumentException("attribute ID");
        }
    }
}
