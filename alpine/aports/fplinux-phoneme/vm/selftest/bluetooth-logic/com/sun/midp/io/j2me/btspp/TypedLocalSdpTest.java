// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.btspp;

import java.util.Enumeration;
import java.util.Hashtable;
import javax.bluetooth.DataElement;
import javax.bluetooth.UUID;
import org.fplinux.phoneme.bluetooth.SdpRecordEncoder;

/**
 * Host checks for the shared typed local SDP encoder and btspp endpoint
 * validation. Uses the real product SdpRecordEncoder and
 * BtsppServiceRecord; no native or radio call is made.
 */
public final class TypedLocalSdpTest {
    private static final String UUID_TEXT = "8CE255C0200A11E0AC640800200C9A66";
    private static final int CHANNEL = 7;
    private static int checks;

    private TypedLocalSdpTest() {
    }

    public static void main(String[] args) throws Exception {
        literalAttributes();
        numericAndSequenceAttributes();
        endpointValidation();
        System.out.println("PM-BT-TYPED-SDP pass=" + checks + " fail=0");
    }

    private static void literalAttributes() throws Exception {
        Hashtable attributes = new Hashtable();
        attributes.put(new Integer(0x0008), new DataElement(
                DataElement.U_INT_1, 0xFF));
        attributes.put(new Integer(0x0200), application(0x0100,
                "FPLinux-typed-v1", true));
        byte[] encoded = SdpRecordEncoder.encodeAttributes(attributes, false);
        require(contains(encoded, "09000808FF"), "availability literal");
        require(contains(encoded,
                "0902003517090100251046504C696E75782D74797065642D76312801"),
                "application literal");
    }

    private static void numericAndSequenceAttributes() throws Exception {
        Hashtable attributes = new Hashtable();
        attributes.put(new Integer(0x0009), new DataElement(
                DataElement.U_INT_2, 0x0100));
        attributes.put(new Integer(0x000A), new DataElement(
                DataElement.U_INT_4, 0x12345678L));
        attributes.put(new Integer(0x000B), new DataElement(
                DataElement.U_INT_8, new byte[] {
                    1, 2, 3, 4, 5, 6, 7, 8
                }));
        attributes.put(new Integer(0x000C), new DataElement(
                DataElement.U_INT_16, new byte[16]));
        attributes.put(new Integer(0x000D), new DataElement(
                DataElement.INT_8, -2L));
        attributes.put(new Integer(0x000E), new DataElement(
                DataElement.INT_16, new byte[16]));
        DataElement alternatives = new DataElement(DataElement.DATALT);
        alternatives.addElement(new DataElement(DataElement.U_INT_1, 1));
        alternatives.addElement(new DataElement(DataElement.STRING, "alt"));
        attributes.put(new Integer(0x0010), alternatives);
        byte[] encoded = SdpRecordEncoder.encodeAttributes(attributes, false);
        require(contains(encoded, "090009090100"), "u16 literal");
        require(contains(encoded, "09000A0A12345678"), "u32 literal");
        require(contains(encoded, "09000B0B0102030405060708"), "u8 literal");
        require(contains(encoded, "09000E14"), "int16 header");
        require(contains(encoded, "0900103D"), "alternative header");
    }

    private static void endpointValidation() throws Exception {
        BtsppServiceRecord record = new BtsppServiceRecord(UUID_TEXT,
                "FPLinuxTypedSDP", CHANNEL, "001122334455", 0);
        record.setAttributeValue(0x0008, new DataElement(
                DataElement.U_INT_1, 0xFF));
        record.setAttributeValue(0x0200, application(0x0100,
                "FPLinux-typed-v1", true));
        record.validateForUpdate();
        record.setHandle(0x1234);
        byte[] encoded = record.encodeRecord();
        require(!contains(encoded, "090000"), "handle is omitted");

        DataElement classes = record.getAttributeValue(0x0001);
        DataElement pdl = record.getAttributeValue(0x0004);
        record.setAttributeValue(0x0001, null);
        expectInvalid(record, "missing service class list");
        record.setAttributeValue(0x0001, classes);

        DataElement changed = changedPdl(pdl, CHANNEL == 30 ? 1 : CHANNEL + 1);
        record.setAttributeValue(0x0004, changed);
        expectInvalid(record, "changed endpoint channel");
        record.setAttributeValue(0x0004, pdl);

        DataElement validClasses = new DataElement(DataElement.DATSEQ);
        validClasses.addElement(new DataElement(DataElement.UUID,
                new UUID(0x1101L)));
        record.setAttributeValue(0x0001, validClasses);
        record.validateForUpdate();

        require(contains(encoded, "09000808FF"), "record availability");
        require(contains(encoded,
                "0902003517090100251046504C696E75782D74797065642D76312801"),
                "record application");
        checks++;
    }

    private static DataElement application(int version, String label,
            boolean enabled) {
        DataElement sequence = new DataElement(DataElement.DATSEQ);
        sequence.addElement(new DataElement(DataElement.U_INT_2, version));
        sequence.addElement(new DataElement(DataElement.STRING, label));
        sequence.addElement(new DataElement(enabled));
        return sequence;
    }

    private static DataElement changedPdl(DataElement pdl, int channel)
            throws Exception {
        DataElement changed = new DataElement(DataElement.DATSEQ);
        Enumeration protocols = (Enumeration) pdl.getValue();
        int index = 0;
        while (protocols.hasMoreElements()) {
            DataElement protocol = (DataElement) protocols.nextElement();
            if (index == 1) {
                changed.addElement(changedProtocol(protocol, channel));
            } else {
                changed.addElement(protocol);
            }
            index++;
        }
        if (index < 2) {
            throw new IllegalStateException("PDL has no RFCOMM layer");
        }
        return changed;
    }

    private static DataElement changedProtocol(DataElement protocol, int channel)
            throws Exception {
        DataElement changed = new DataElement(DataElement.DATSEQ);
        Enumeration values = (Enumeration) protocol.getValue();
        boolean replaced = false;
        while (values.hasMoreElements()) {
            Object value = values.nextElement();
            if (!replaced && value instanceof DataElement &&
                    ((DataElement) value).getDataType() == DataElement.U_INT_1) {
                changed.addElement(new DataElement(DataElement.U_INT_1, channel));
                replaced = true;
            } else {
                changed.addElement((DataElement) value);
            }
        }
        if (!replaced) {
            throw new IllegalStateException("RFCOMM channel not found");
        }
        return changed;
    }

    private static void expectInvalid(BtsppServiceRecord record, String label) {
        try {
            record.validateForUpdate();
            throw new IllegalStateException(label);
        } catch (IllegalArgumentException expected) {
            checks++;
        }
    }

    private static boolean contains(byte[] data, String hex) {
        byte[] wanted = bytes(hex);
        for (int i = 0; i <= data.length - wanted.length; i++) {
            boolean match = true;
            for (int j = 0; j < wanted.length; j++) {
                if (data[i + j] != wanted[j]) {
                    match = false;
                    break;
                }
            }
            if (match) {
                return true;
            }
        }
        return false;
    }

    private static byte[] bytes(String hex) {
        byte[] result = new byte[hex.length() / 2];
        for (int i = 0; i < result.length; i++) {
            result[i] = (byte) Integer.parseInt(
                    hex.substring(i * 2, i * 2 + 2), 16);
        }
        return result;
    }

    private static void require(boolean condition, String label) {
        if (!condition) {
            throw new IllegalStateException(label);
        }
        checks++;
    }
}
