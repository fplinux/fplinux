// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import java.io.IOException;
import java.util.Enumeration;
import java.util.Hashtable;
import javax.bluetooth.DataElement;
import javax.bluetooth.RemoteDevice;
import javax.bluetooth.ServiceRecord;
import javax.bluetooth.ServiceRegistrationException;
import javax.bluetooth.UUID;
import org.fplinux.phoneme.bluetooth.LocalService;
import org.fplinux.phoneme.bluetooth.LocalServiceRecord;
import org.fplinux.phoneme.bluetooth.SdpRecordEncoder;
import org.fplinux.phoneme.bluetooth.sdp.ServiceEndpoint;

/**
 * Local GOEP service record for one RFCOMM listener.
 *
 * <p>The mandatory template is the JSR-82 btgoep shape: the application UUID
 * in ServiceClassIDList, and an L2CAP/RFCOMM/OBEX ProtocolDescriptorList with
 * the real RFCOMM channel. The record is mutable through the public
 * ServiceRecord methods; publication is owned by the notifier that holds the
 * listener, and update rejects a missing mandatory attribute or a changed
 * endpoint.</p>
 */
public final class GoepServiceRecord
        implements ServiceRecord, LocalServiceRecord {
    private static final int HANDLE = 0x0000;
    private static final int SERVICE_CLASS_ID_LIST = 0x0001;
    private static final int PROTOCOL_DESCRIPTOR_LIST = 0x0004;
    private static final int BROWSE_GROUP_LIST = 0x0005;
    private static final int SERVICE_NAME = 0x0100;
    private static final int MAX_ATTRIBUTE = 0xFFFF;
    private static final int MAX_RECORD_BYTES = 0xFFFF;

    private static final long OBEX_PROTOCOL = 0x0008L;

    private final String uuidText;
    private final int channel;
    private final String localAddress;
    private final Hashtable attributes = new Hashtable();
    private LocalService owner;
    private int serviceClasses;

    public GoepServiceRecord(String uuidText, String name, int channel,
            String localAddress) {
        this.uuidText = uuidText;
        this.channel = channel;
        this.localAddress = localAddress;
        build(name);
    }

    public void setOwner(LocalService value) {
        owner = value;
    }

    public LocalService serviceOwner() {
        return owner;
    }

    public void setHandle(int value) {
        attributes.put(new Integer(HANDLE),
                new DataElement(DataElement.U_INT_4, value & 0xFFFFFFFFL));
    }

    public synchronized int getDeviceServiceClasses() {
        return serviceClasses;
    }

    public byte[] encodeForRegistration() throws ServiceRegistrationException {
        try {
            validateStructure();
            return encode();
        } catch (IllegalArgumentException e) {
            throw new ServiceRegistrationException(e.toString());
        } catch (IOException e) {
            throw new ServiceRegistrationException(e.toString());
        }
    }

    public byte[] encodeForUpdate() throws ServiceRegistrationException {
        try {
            validateStructure();
            return encode();
        } catch (IOException e) {
            throw new ServiceRegistrationException(e.toString());
        }
    }

    public void validateForRegistration()
            throws ServiceRegistrationException {
        try {
            validateStructure();
        } catch (IllegalArgumentException e) {
            throw new ServiceRegistrationException(e.toString());
        }
    }

    private void validateStructure() {
        DataElement classes = getAttributeValue(SERVICE_CLASS_ID_LIST);
        if (classes == null
                || classes.getDataType() != DataElement.DATSEQ
                || classes.getSize() == 0) {
            throw new IllegalArgumentException("missing ServiceClassIDList");
        }
        Enumeration values = (Enumeration) classes.getValue();
        while (values.hasMoreElements()) {
            Object value = values.nextElement();
            if (!(value instanceof DataElement)
                    || ((DataElement) value).getDataType() != DataElement.UUID) {
                throw new IllegalArgumentException(
                        "malformed ServiceClassIDList");
            }
        }
        DataElement pdl = getAttributeValue(PROTOCOL_DESCRIPTOR_LIST);
        if (pdl == null || pdl.getDataType() != DataElement.DATSEQ) {
            throw new IllegalArgumentException(
                    "ProtocolDescriptorList must be a DATSEQ");
        }
        ServiceEndpoint endpoint = ServiceEndpoint
                .fromProtocolDescriptorList(pdl);
        if (endpoint == null
                || endpoint.getProtocol() != ServiceEndpoint.PROTOCOL_BTGOEP
                || endpoint.getRfcommChannel() != channel) {
            throw new IllegalArgumentException(
                    "ProtocolDescriptorList is not this GOEP listener");
        }
    }

    private byte[] encode() throws IOException, ServiceRegistrationException {
        byte[] record = SdpRecordEncoder.encodeAttributes(attributes, false);
        if (record.length > MAX_RECORD_BYTES) {
            throw new ServiceRegistrationException(
                    "SDP record exceeds " + MAX_RECORD_BYTES + " bytes");
        }
        return record;
    }

    private void build(String name) {
        UUID serviceUuid = new UUID(uuidText, uuidText.length() <= 8);
        DataElement serviceClass = new DataElement(DataElement.DATSEQ);
        serviceClass.addElement(new DataElement(DataElement.UUID, serviceUuid));
        attributes.put(new Integer(SERVICE_CLASS_ID_LIST), serviceClass);

        DataElement l2cap = new DataElement(DataElement.DATSEQ);
        l2cap.addElement(new DataElement(DataElement.UUID, new UUID(0x0100L)));
        DataElement rfcomm = new DataElement(DataElement.DATSEQ);
        rfcomm.addElement(new DataElement(DataElement.UUID, new UUID(0x0003L)));
        rfcomm.addElement(new DataElement(DataElement.U_INT_1, channel));
        DataElement obex = new DataElement(DataElement.DATSEQ);
        obex.addElement(new DataElement(DataElement.UUID,
                new UUID(OBEX_PROTOCOL)));
        DataElement protocols = new DataElement(DataElement.DATSEQ);
        protocols.addElement(l2cap);
        protocols.addElement(rfcomm);
        protocols.addElement(obex);
        attributes.put(new Integer(PROTOCOL_DESCRIPTOR_LIST), protocols);

        DataElement browse = new DataElement(DataElement.DATSEQ);
        browse.addElement(new DataElement(DataElement.UUID, new UUID(0x1002L)));
        attributes.put(new Integer(BROWSE_GROUP_LIST), browse);

        attributes.put(new Integer(SERVICE_NAME),
                new DataElement(DataElement.STRING, name));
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
        DataElement pdl = getAttributeValue(PROTOCOL_DESCRIPTOR_LIST);
        if (pdl == null || pdl.getDataType() != DataElement.DATSEQ) {
            return null;
        }
        ServiceEndpoint endpoint = ServiceEndpoint
                .fromProtocolDescriptorList(pdl);
        if (endpoint == null
                || endpoint.getProtocol() != ServiceEndpoint.PROTOCOL_BTGOEP
                || endpoint.getRfcommChannel() != channel) {
            return null;
        }
        boolean authenticate = requiredSecurity != NOAUTHENTICATE_NOENCRYPT;
        boolean encrypt = requiredSecurity == AUTHENTICATE_ENCRYPT;
        return "btgoep://" + localAddress + ":" + channel
                + ";authenticate=" + (authenticate ? "true" : "false")
                + ";encrypt=" + (encrypt ? "true" : "false")
                + ";master=" + (mustBeMaster ? "true" : "false");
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

    private static void checkAttribute(int attrID) {
        if (attrID < 0 || attrID > MAX_ATTRIBUTE) {
            throw new IllegalArgumentException("attribute ID");
        }
    }
}
