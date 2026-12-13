// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.btspp;

import java.io.IOException;
import java.util.Hashtable;
import javax.bluetooth.DataElement;
import javax.bluetooth.UUID;
import org.fplinux.phoneme.bluetooth.SdpRecordEncoder;

/**
 * Host delta checks for localized local SDP encoding, strict btspp endpoint
 * validation, encoded capacity and actual class-list serialization.
 */
public final class TypedSdpDeltaTest {
    private static final String UUID_TEXT = "8CE255C0200A11E0AC640800200C9A66";
    private static int checks;

    private TypedSdpDeltaTest() {
    }

    public static void main(String[] args) throws Exception {
        localizedStrings();
        numericAndAlternativeLiterals();
        btsppEndpointAndClassUpdate();
        capacityAndGenericEndpoints();
        System.out.println("PM-BT-TYPED-SDP-DELTA pass=" + checks + " fail=0");
    }

    private static void localizedStrings() throws Exception {
        Hashtable latin = new Hashtable();
        latin.put(new Integer(0x0006), languageBase(4));
        latin.put(new Integer(0x0101), new DataElement(
                DataElement.STRING, "Caf\u00e9"));
        require(contains(SdpRecordEncoder.encodeAttributes(latin, false),
                "0901012504436166E9"), "ISO-8859-1 localized string");

        Hashtable utf = new Hashtable();
        utf.put(new Integer(0x0006), languageBase(106));
        utf.put(new Integer(0x0101), new DataElement(
                DataElement.STRING, "Caf\u00e9"));
        require(contains(SdpRecordEncoder.encodeAttributes(utf, false),
                "0901012505436166C3A9"), "UTF-8 localized string");

        Hashtable ascii = new Hashtable();
        ascii.put(new Integer(0x0006), languageBase(3));
        ascii.put(new Integer(0x0101), new DataElement(
                DataElement.STRING, "Caf\u00e9"));
        expectEncodingFailure(ascii, "US-ASCII rejects non-ASCII");
    }

    private static void numericAndAlternativeLiterals() throws Exception {
        Hashtable attributes = new Hashtable();
        attributes.put(new Integer(0x0201), new DataElement(
                DataElement.U_INT_4, 0x12345678L));
        attributes.put(new Integer(0x0202), alternative());
        attributes.put(new Integer(0x0203), new DataElement(
                DataElement.U_INT_8, new byte[] {
                    1, 2, 3, 4, 5, 6, 7, 8
                }));
        attributes.put(new Integer(0x0204), new DataElement(
                DataElement.INT_16, new byte[16]));
        byte[] encoded = SdpRecordEncoder.encodeAttributes(attributes, false);
        require(contains(encoded, "0902010A12345678"), "numeric literal");
        require(contains(encoded, "0902023D050801250178"),
                "DATALT literal on user ID");
        require(contains(encoded, "0902030B0102030405060708"),
                "U_INT_8 literal on user ID");
        require(contains(encoded, "09020414"), "INT_16 literal on user ID");
    }

    private static void btsppEndpointAndClassUpdate() throws Exception {
        BtsppServiceRecord record = new BtsppServiceRecord(UUID_TEXT,
                "FPLinuxTypedSDP", 7, "001122334455", 0);
        record.setAttributeValue(0x0008, new DataElement(
                DataElement.U_INT_1, 0xFF));
        record.setAttributeValue(0x0200, application(0x0100,
                "FPLinux-typed-v1", true));
        record.setAttributeValue(0x0006, languageBase(4));
        record.setAttributeValue(0x0101, new DataElement(
                DataElement.STRING, "Caf\u00e9"));
        record.validateForUpdate();
        require(contains(record.encodeRecord(), "0901012504436166E9"),
                "record localized string");
        record.setHandle(0x1234);
        require(!contains(record.encodeRecord(), "090000"),
                "handle omitted on update bytes");

        DataElement pdl = record.getAttributeValue(0x0004);
        DataElement alternatives = new DataElement(DataElement.DATALT);
        alternatives.addElement(pdl);
        record.setAttributeValue(0x0004, alternatives);
        expectInvalid(record, "outer DATALT PDL");
        record.setAttributeValue(0x0004, pdl);

        DataElement classes = new DataElement(DataElement.DATSEQ);
        classes.addElement(new DataElement(DataElement.UUID,
                new UUID(0x1101L)));
        classes.addElement(new DataElement(DataElement.UUID,
                new UUID(0x1102L)));
        record.setAttributeValue(0x0001, classes);
        record.validateForUpdate();
        require(contains(record.encodeRecord(),
                "0900013506191101191102"),
                "replaced class list is serialized");
    }

    private static void capacityAndGenericEndpoints() throws Exception {
        Hashtable large = new Hashtable();
        StringBuffer text = new StringBuffer(70000);
        for (int i = 0; i < 70000; i++) {
            text.append('A');
        }
        large.put(new Integer(0x0205), new DataElement(
                DataElement.STRING, text.toString()));
        try {
            SdpRecordEncoder.encodeAttributes(large, false);
            throw new IllegalStateException("oversized record accepted");
        } catch (SdpRecordEncoder.RecordTooLargeException expected) {
            checks++;
        }

        Hashtable l2cap = new Hashtable();
        l2cap.put(new Integer(0x0004), l2capPdl());
        require(SdpRecordEncoder.encodeAttributes(l2cap, false).length > 0,
                "L2CAP PDL encodes");
        Hashtable goep = new Hashtable();
        goep.put(new Integer(0x0004), goepPdl());
        require(SdpRecordEncoder.encodeAttributes(goep, false).length > 0,
                "GOEP PDL encodes");
    }

    private static DataElement languageBase(int mib) {
        DataElement list = new DataElement(DataElement.DATSEQ);
        list.addElement(new DataElement(DataElement.U_INT_2, 0x656EL));
        list.addElement(new DataElement(DataElement.U_INT_2, mib));
        list.addElement(new DataElement(DataElement.U_INT_2, 0x0100L));
        return list;
    }

    private static DataElement alternative() {
        DataElement alternative = new DataElement(DataElement.DATALT);
        alternative.addElement(new DataElement(DataElement.U_INT_1, 1));
        alternative.addElement(new DataElement(DataElement.STRING, "x"));
        return alternative;
    }

    private static DataElement application(int version, String label,
            boolean enabled) {
        DataElement sequence = new DataElement(DataElement.DATSEQ);
        sequence.addElement(new DataElement(DataElement.U_INT_2, version));
        sequence.addElement(new DataElement(DataElement.STRING, label));
        sequence.addElement(new DataElement(enabled));
        return sequence;
    }

    private static DataElement l2capPdl() {
        DataElement l2cap = new DataElement(DataElement.DATSEQ);
        l2cap.addElement(new DataElement(DataElement.UUID, new UUID(0x0100L)));
        l2cap.addElement(new DataElement(DataElement.U_INT_2, 0x1001L));
        DataElement pdl = new DataElement(DataElement.DATSEQ);
        pdl.addElement(l2cap);
        return pdl;
    }

    private static DataElement goepPdl() {
        DataElement l2cap = new DataElement(DataElement.DATSEQ);
        l2cap.addElement(new DataElement(DataElement.UUID, new UUID(0x0100L)));
        DataElement rfcomm = new DataElement(DataElement.DATSEQ);
        rfcomm.addElement(new DataElement(DataElement.UUID, new UUID(0x0003L)));
        rfcomm.addElement(new DataElement(DataElement.U_INT_1, 7));
        DataElement obex = new DataElement(DataElement.DATSEQ);
        obex.addElement(new DataElement(DataElement.UUID, new UUID(0x0008L)));
        DataElement pdl = new DataElement(DataElement.DATSEQ);
        pdl.addElement(l2cap);
        pdl.addElement(rfcomm);
        pdl.addElement(obex);
        return pdl;
    }

    private static void expectInvalid(BtsppServiceRecord record, String label) {
        try {
            record.validateForUpdate();
            throw new IllegalStateException(label);
        } catch (IllegalArgumentException expected) {
            checks++;
        }
    }

    private static void expectEncodingFailure(Hashtable attributes,
            String label) throws Exception {
        try {
            SdpRecordEncoder.encodeAttributes(attributes, false);
            throw new IllegalStateException(label);
        } catch (IOException expected) {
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
