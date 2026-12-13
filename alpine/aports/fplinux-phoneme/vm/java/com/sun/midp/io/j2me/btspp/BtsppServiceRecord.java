// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.btspp;

import java.io.IOException;
import java.util.Enumeration;
import java.util.Hashtable;
import javax.bluetooth.DataElement;
import javax.bluetooth.RemoteDevice;
import javax.bluetooth.ServiceRecord;
import javax.bluetooth.UUID;
import org.fplinux.phoneme.bluetooth.LocalService;
import org.fplinux.phoneme.bluetooth.LocalServiceRecord;
import org.fplinux.phoneme.bluetooth.SdpRecordEncoder;
import org.fplinux.phoneme.bluetooth.sdp.ServiceEndpoint;

/**
 * Minimal local SPP service record for a numeric RFCOMM listener.
 *
 * <p>The published record is the standard SPP shape: ServiceClassIDList,
 * L2CAP/RFCOMM ProtocolDescriptorList with the real channel, PublicBrowseGroup,
 * BluetoothProfileDescriptorList and ServiceName. Updates may change valid
 * attributes, including a valid ServiceClassIDList, while the live listener
 * keeps ownership of the RFCOMM endpoint. A missing or malformed mandatory
 * attribute or a changed channel is rejected before the registry is touched.</p>
 */
final class BtsppServiceRecord implements ServiceRecord, LocalServiceRecord {
    private static final int HANDLE = 0x0000;
    private static final int SERVICE_CLASS_ID_LIST = 0x0001;
    private static final int PROTOCOL_DESCRIPTOR_LIST = 0x0004;
    private static final int BROWSE_GROUP_LIST = 0x0005;
    private static final int PROFILE_DESCRIPTOR_LIST = 0x0009;
    private static final int SERVICE_NAME = 0x0100;
    private static final int MAX_ATTRIBUTE = 0xFFFF;

    private final String uuidText;
    private final int channel;
    private final String localAddress;
    private final int security;
    private final Hashtable attributes = new Hashtable();
    private LocalService owner;
    private int handle = -1;
    private int serviceClasses;

    BtsppServiceRecord(String uuidText, String name, int channel,
            String localAddress, int security) {
        this.uuidText = uuidText;
        this.channel = channel;
        this.localAddress = localAddress;
        this.security = security;
        build(name, -1);
    }

    void setOwner(LocalService value) {
        owner = value;
    }

    public LocalService serviceOwner() {
        return owner;
    }

    void setHandle(int value) {
        handle = value;
        attributes.put(new Integer(HANDLE),
                new DataElement(DataElement.U_INT_4, value & 0xFFFFFFFFL));
    }

    int handle() {
        return handle;
    }

    String uuidText() {
        return uuidText;
    }

    int channel() {
        return channel;
    }

    /** Validates the attributes that the live listener endpoint owns. */
    void validateForUpdate() {
        DataElement classes = getAttributeValue(SERVICE_CLASS_ID_LIST);
        if (!validServiceClasses(classes)) {
            throw new IllegalArgumentException("service class list");
        }
        DataElement pdl = getAttributeValue(PROTOCOL_DESCRIPTOR_LIST);
        if (pdl == null || pdl.getDataType() != DataElement.DATSEQ) {
            throw new IllegalArgumentException("protocol descriptor list");
        }
        ServiceEndpoint endpoint =
                ServiceEndpoint.fromProtocolDescriptorList(pdl);
        if (endpoint == null ||
                endpoint.getProtocol() != ServiceEndpoint.PROTOCOL_BTSPP ||
                endpoint.getRfcommChannel() != channel) {
            throw new IllegalArgumentException("protocol descriptor list");
        }
    }

    private boolean validEndpoint(DataElement pdl) {
        if (pdl == null || pdl.getDataType() != DataElement.DATSEQ) {
            return false;
        }
        ServiceEndpoint endpoint =
                ServiceEndpoint.fromProtocolDescriptorList(pdl);
        return endpoint != null
                && endpoint.getProtocol() == ServiceEndpoint.PROTOCOL_BTSPP
                && endpoint.getRfcommChannel() == channel;
    }

    /** Encodes the live attribute table without the owned SDP handle. */
    byte[] encodeRecord() throws IOException {
        return SdpRecordEncoder.encodeAttributes(attributes, false);
    }

    private static boolean validServiceClasses(DataElement classes) {
        if (classes == null || classes.getDataType() != DataElement.DATSEQ ||
                classes.getSize() == 0) {
            return false;
        }
        Enumeration values = (Enumeration) classes.getValue();
        while (values.hasMoreElements()) {
            Object value = values.nextElement();
            if (!(value instanceof DataElement) ||
                    ((DataElement) value).getDataType() != DataElement.UUID) {
                return false;
            }
        }
        return true;
    }

    synchronized int getDeviceServiceClasses() {
        return serviceClasses;
    }

    private void build(String name, int recordHandle) {
        attributes.clear();
        buildInto(attributes, name, recordHandle);
    }

    private void buildInto(Hashtable target, String name, int recordHandle) {
        UUID serviceUuid = new UUID(uuidText, uuidText.length() <= 8);
        DataElement serviceClass = new DataElement(DataElement.DATSEQ);
        serviceClass.addElement(new DataElement(DataElement.UUID, serviceUuid));
        UUID spp = new UUID(0x1101L);
        if (!spp.equals(serviceUuid)) {
            serviceClass.addElement(new DataElement(DataElement.UUID, spp));
        }
        target.put(new Integer(SERVICE_CLASS_ID_LIST), serviceClass);

        DataElement l2cap = new DataElement(DataElement.DATSEQ);
        l2cap.addElement(new DataElement(DataElement.UUID, new UUID(0x0100L)));
        DataElement rfcomm = new DataElement(DataElement.DATSEQ);
        rfcomm.addElement(new DataElement(DataElement.UUID, new UUID(0x0003L)));
        rfcomm.addElement(new DataElement(DataElement.U_INT_1, channel));
        DataElement protocols = new DataElement(DataElement.DATSEQ);
        protocols.addElement(l2cap);
        protocols.addElement(rfcomm);
        target.put(new Integer(PROTOCOL_DESCRIPTOR_LIST), protocols);

        DataElement browse = new DataElement(DataElement.DATSEQ);
        browse.addElement(new DataElement(DataElement.UUID, new UUID(0x1002L)));
        target.put(new Integer(BROWSE_GROUP_LIST), browse);

        DataElement profile = new DataElement(DataElement.DATSEQ);
        profile.addElement(new DataElement(DataElement.UUID, spp));
        profile.addElement(new DataElement(DataElement.U_INT_2, 0x0100L));
        DataElement profiles = new DataElement(DataElement.DATSEQ);
        profiles.addElement(profile);
        target.put(new Integer(PROFILE_DESCRIPTOR_LIST), profiles);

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
        if (requiredSecurity < NOAUTHENTICATE_NOENCRYPT ||
                requiredSecurity > AUTHENTICATE_ENCRYPT) {
            throw new IllegalArgumentException("security level");
        }
        if (!validEndpoint(getAttributeValue(PROTOCOL_DESCRIPTOR_LIST))) {
            return null;
        }
        boolean authenticate = requiredSecurity != NOAUTHENTICATE_NOENCRYPT;
        boolean encrypt = requiredSecurity == AUTHENTICATE_ENCRYPT;
        return "btspp://" + localAddress + ":" + channel +
                ";authenticate=" + (authenticate ? "true" : "false") +
                ";encrypt=" + (encrypt ? "true" : "false") +
                ";master=" + (mustBeMaster ? "true" : "false");
    }

    public synchronized void setDeviceServiceClasses(int classes) {
        if (classes == 0 || (classes & ~0x00FF0000) != 0 ||
                (classes & 0x00002000) != 0) {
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

    private static void checkAttribute(int attrID) {
        if (attrID < 0 || attrID > MAX_ATTRIBUTE) {
            throw new IllegalArgumentException("attribute ID");
        }
    }


}
