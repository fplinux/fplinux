// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth;

import java.io.IOException;
import java.io.UnsupportedEncodingException;
import java.util.Enumeration;
import java.util.Hashtable;
import javax.bluetooth.DataElement;
import javax.bluetooth.UUID;

/**
 * Serializes a local service-record attribute table into the SDP attribute
 * list bytes accepted by the private org.fplinux.SdpRecords1 registry.
 *
 * <p>The encoder owns only SDP value syntax. Endpoint and service-record
 * policy stay with the transport that builds the attributes. The record
 * handle is omitted unless the caller asks for it: registration assigns one
 * and update must retain the handle already owned by the registry.</p>
 */
public final class SdpRecordEncoder {
    private static final int ATTRIBUTE_ID = 0x0000;
    private static final int MAX_ATTRIBUTE = 0xFFFF;
    private static final int MAX_RECORD_BYTES = 0xFFFF;
    private static final int ATTR_LANGUAGE_BASE = 0x0006;
    private static final int LANGUAGE_BASE_MIN = 0x0100;
    private static final int LANGUAGE_BASE_MAX = 0x01FF;
    private static final int MAX_LANGUAGE_BASES = 16;
    private static final int MIB_US_ASCII = 3;
    private static final int MIB_ISO_8859_1 = 4;
    private static final int MIB_UTF_8 = 106;

    private SdpRecordEncoder() {
    }

    /** Raised when the encoded attribute list cannot fit 65535 bytes. */
    public static final class RecordTooLargeException extends IOException {
        RecordTooLargeException() {
            super("SDP record exceeds 65535 bytes");
        }
    }

    public static byte[] encodeAttributes(Hashtable attributes,
            boolean includeHandle) throws IOException {
        if (attributes == null) {
            throw new NullPointerException("attributes");
        }
        int[] ids = attributeIds(attributes, includeHandle);
        LanguageContext language = languageContext(attributes);
        Buffer content = new Buffer();
        for (int i = 0; i < ids.length; i++) {
            Object value = attributes.get(new Integer(ids[i]));
            if (!(value instanceof DataElement)) {
                throw new IOException("attribute " + ids[i]
                        + " is not a DataElement");
            }
            content.write(0x09);
            appendUint16(content, ids[i]);
            appendElement(content, (DataElement) value, ids[i], language);
        }
        Buffer record = new Buffer();
        appendSequence(record, content, 0x30);
        return record.toByteArray();
    }

    private static int[] attributeIds(Hashtable attributes,
            boolean includeHandle) {
        int count = 0;
        for (Enumeration keys = attributes.keys(); keys.hasMoreElements();) {
            int id = ((Integer) keys.nextElement()).intValue();
            if (id < 0 || id > MAX_ATTRIBUTE) {
                continue;
            }
            if (!includeHandle && id == ATTRIBUTE_ID) {
                continue;
            }
            count++;
        }
        int[] ids = new int[count];
        int index = 0;
        for (Enumeration keys = attributes.keys(); keys.hasMoreElements();) {
            int id = ((Integer) keys.nextElement()).intValue();
            if (id < 0 || id > MAX_ATTRIBUTE) {
                continue;
            }
            if (!includeHandle && id == ATTRIBUTE_ID) {
                continue;
            }
            ids[index++] = id;
        }
        for (int i = 1; i < ids.length; i++) {
            int value = ids[i];
            int j = i - 1;
            while (j >= 0 && ids[j] > value) {
                ids[j + 1] = ids[j];
                j--;
            }
            ids[j + 1] = value;
        }
        return ids;
    }

    private static void appendElement(Buffer out, DataElement element,
            int attributeId, LanguageContext language) throws IOException {
        int type = element.getDataType();
        switch (type) {
        case DataElement.NULL:
            out.write(0x00);
            return;
        case DataElement.U_INT_1:
        case DataElement.INT_1:
            out.write(type);
            out.write((int) element.getLong() & 0xFF);
            return;
        case DataElement.U_INT_2:
        case DataElement.INT_2:
            out.write(type);
            appendUint16(out, (int) element.getLong() & 0xFFFF);
            return;
        case DataElement.U_INT_4:
        case DataElement.INT_4:
            out.write(type);
            appendUint32(out, element.getLong());
            return;
        case DataElement.INT_8:
            out.write(type);
            appendUint64(out, element.getLong());
            return;
        case DataElement.U_INT_8:
        case DataElement.U_INT_16:
        case DataElement.INT_16:
            out.write(type);
            out.write((byte[]) element.getValue());
            return;
        case DataElement.UUID:
            appendUuid(out, (UUID) element.getValue());
            return;
        case DataElement.STRING:
            appendText(out, 0x20, (String) element.getValue(), attributeId,
                    language);
            return;
        case DataElement.URL:
            appendText(out, 0x40, (String) element.getValue(), -1, null);
            return;
        case DataElement.BOOL:
            out.write(0x28);
            out.write(element.getBoolean() ? 1 : 0);
            return;
        case DataElement.DATSEQ:
        case DataElement.DATALT:
            appendSequence(out, sequenceContent(element), type);
            return;
        default:
            throw new IOException("unsupported SDP data element type "
                    + type);
        }
    }

    private static Buffer sequenceContent(DataElement element)
            throws IOException {
        Buffer content = new Buffer();
        Enumeration values = (Enumeration) element.getValue();
        while (values.hasMoreElements()) {
            Object value = values.nextElement();
            if (!(value instanceof DataElement)) {
                throw new IOException("sequence member is not a DataElement");
            }
            appendElement(content, (DataElement) value, -1, null);
        }
        return content;
    }

    private static void appendText(Buffer out, int type, String text,
            int attributeId, LanguageContext language) throws IOException {
        if (text == null) {
            throw new IOException("null SDP text");
        }
        int mib = language == null ? -1 : language.mibFor(attributeId);
        byte[] bytes;
        try {
            if (mib == -1 || mib == MIB_UTF_8) {
                bytes = text.getBytes("UTF-8");
            } else if (mib == MIB_ISO_8859_1) {
                for (int i = 0; i < text.length(); i++) {
                    if (text.charAt(i) > 0xFF) {
                        throw new IOException(
                                "character is not representable in ISO-8859-1");
                    }
                }
                bytes = text.getBytes("ISO-8859-1");
            } else if (mib == MIB_US_ASCII) {
                for (int i = 0; i < text.length(); i++) {
                    if (text.charAt(i) > 0x7F) {
                        throw new IOException(
                                "non-ASCII character in US-ASCII STRING");
                    }
                }
                bytes = text.getBytes("US-ASCII");
            } else {
                throw new IOException("unsupported SDP text encoding MIB "
                        + mib);
            }
        } catch (UnsupportedEncodingException e) {
            throw new IOException("SDP text encoding is unavailable");
        }
        appendSizedElement(out, type, bytes);
    }

    private static void appendUuid(Buffer out, UUID uuid)
            throws IOException {
        byte[] value = paddedUuidBytes(uuid.toString());
        if (isBaseUuid(value)) {
            long number = ((long) (value[0] & 0xFF) << 24)
                    | ((long) (value[1] & 0xFF) << 16)
                    | ((long) (value[2] & 0xFF) << 8)
                    | (value[3] & 0xFF);
            if (number <= 0xFFFFL) {
                out.write(0x19);
                appendUint16(out, (int) number);
                return;
            }
            if (number <= 0xFFFFFFFFL) {
                out.write(0x1A);
                appendUint32(out, number);
                return;
            }
        }
        out.write(0x1C);
        out.write(value);
    }

    private static boolean isBaseUuid(byte[] value) {
        int[] tail = {
            0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0x80,
            0x5F, 0x9B, 0x34, 0xFB
        };
        for (int i = 0; i < tail.length; i++) {
            if ((value[i + 4] & 0xFF) != tail[i]) {
                return false;
            }
        }
        return true;
    }

    private static byte[] paddedUuidBytes(String text) throws IOException {
        if (text.length() > 32) {
            throw new IOException("UUID text is too long");
        }
        byte[] result = new byte[16];
        int padding = 32 - text.length();
        int nibble = 0;
        for (int i = 0; i < 32; i++) {
            int value;
            if (i < padding) {
                value = 0;
            } else {
                value = hexValue(text.charAt(i - padding));
                if (value < 0) {
                    throw new IOException("invalid UUID digit");
                }
            }
            if ((i & 1) == 0) {
                nibble = value << 4;
            } else {
                result[i >>> 1] = (byte) (nibble | value);
            }
        }
        return result;
    }

    private static int hexValue(char c) {
        if (c >= '0' && c <= '9') {
            return c - '0';
        }
        if (c >= 'A' && c <= 'F') {
            return c - 'A' + 10;
        }
        if (c >= 'a' && c <= 'f') {
            return c - 'a' + 10;
        }
        return -1;
    }

    private static void appendSequence(Buffer out, Buffer content, int type)
            throws IOException {
        int length = content.size();
        if (length <= 0xFF) {
            out.write(type | 5);
            out.write(length);
        } else if (length <= 0xFFFF) {
            out.write(type | 6);
            appendUint16(out, length);
        } else {
            out.write(type | 7);
            appendUint32(out, (long) length);
        }
        out.write(content);
    }

    private static void appendSizedElement(Buffer out, int type, byte[] value)
            throws IOException {
        int length = value.length;
        if (length > MAX_RECORD_BYTES) {
            throw new RecordTooLargeException();
        }
        if (length <= 0xFF) {
            out.write(type | 5);
            out.write(length);
        } else if (length <= 0xFFFF) {
            out.write(type | 6);
            appendUint16(out, length);
        } else {
            out.write(type | 7);
            appendUint32(out, (long) length);
        }
        out.write(value);
    }

    private static void appendUint16(Buffer out, int value)
            throws RecordTooLargeException {
        out.write((value >>> 8) & 0xFF);
        out.write(value & 0xFF);
    }

    private static void appendUint32(Buffer out, long value)
            throws RecordTooLargeException {
        out.write((int) (value >>> 24) & 0xFF);
        out.write((int) (value >>> 16) & 0xFF);
        out.write((int) (value >>> 8) & 0xFF);
        out.write((int) value & 0xFF);
    }

    private static void appendUint64(Buffer out, long value)
            throws RecordTooLargeException {
        for (int shift = 56; shift >= 0; shift -= 8) {
            out.write((int) (value >>> shift) & 0xFF);
        }
    }

    private static LanguageContext languageContext(Hashtable attributes)
            throws IOException {
        Object raw = attributes.get(new Integer(ATTR_LANGUAGE_BASE));
        if (raw == null) {
            return LanguageContext.EMPTY;
        }
        if (!(raw instanceof DataElement) ||
                ((DataElement) raw).getDataType() != DataElement.DATSEQ) {
            throw new IOException("malformed LanguageBaseAttributeIDList");
        }
        DataElement list = (DataElement) raw;
        int total = list.getSize();
        if (total == 0 || total % 3 != 0 ||
                total > MAX_LANGUAGE_BASES * 3) {
            throw new IOException("malformed LanguageBaseAttributeIDList");
        }
        int[] bases = new int[total / 3];
        int[] mibs = new int[total / 3];
        Enumeration values = (Enumeration) list.getValue();
        int index = 0;
        while (values.hasMoreElements()) {
            Object item = values.nextElement();
            if (!(item instanceof DataElement) ||
                    ((DataElement) item).getDataType() != DataElement.U_INT_2) {
                throw new IOException("malformed language base triplet");
            }
            int value = (int) ((DataElement) item).getLong();
            if (index % 3 == 2) {
                int base = value;
                if (base < LANGUAGE_BASE_MIN || base > LANGUAGE_BASE_MAX) {
                    throw new IOException("invalid language attribute base");
                }
                if (index == 2 && base != LANGUAGE_BASE_MIN) {
                    throw new IOException("primary language base is not 0x0100");
                }
                bases[index / 3] = base;
            } else if (index % 3 == 1) {
                mibs[index / 3] = value;
            }
            index++;
        }
        if (index != total) {
            throw new IOException("malformed LanguageBaseAttributeIDList");
        }
        return new LanguageContext(bases, mibs);
    }

    private static final class LanguageContext {
        static final LanguageContext EMPTY =
                new LanguageContext(new int[0], new int[0]);

        private final int[] bases;
        private final int[] mibs;

        LanguageContext(int[] bases, int[] mibs) {
            this.bases = new int[bases.length];
            this.mibs = new int[mibs.length];
            System.arraycopy(bases, 0, this.bases, 0, bases.length);
            System.arraycopy(mibs, 0, this.mibs, 0, mibs.length);
        }

        int mibFor(int attributeId) {
            if (attributeId < LANGUAGE_BASE_MIN ||
                    attributeId > LANGUAGE_BASE_MAX) {
                return -1;
            }
            for (int i = 0; i < bases.length; i++) {
                int offset = attributeId - bases[i];
                if (offset == 0 || offset == 1 || offset == 2) {
                    return mibs[i];
                }
            }
            return -1;
        }
    }

    private static final class Buffer {
        private byte[] data = new byte[128];
        private int length;

        int size() {
            return length;
        }

        void write(int value) throws RecordTooLargeException {
            if (length == MAX_RECORD_BYTES) {
                throw new RecordTooLargeException();
            }
            if (length == data.length) {
                int capacity = data.length > MAX_RECORD_BYTES / 2 ?
                                       MAX_RECORD_BYTES : data.length * 2;
                byte[] grown = new byte[capacity];
                System.arraycopy(data, 0, grown, 0, length);
                data = grown;
            }
            data[length++] = (byte) value;
        }

        void write(Buffer value) throws IOException {
            write(value.toByteArray());
        }

        void write(byte[] value) throws IOException {
            if (value == null) {
                throw new IOException("null SDP byte array");
            }
            if (value.length > MAX_RECORD_BYTES - length) {
                throw new RecordTooLargeException();
            }
            if (length + value.length > data.length) {
                int capacity = data.length;
                while (capacity < length + value.length) {
                    capacity = capacity > MAX_RECORD_BYTES / 2 ?
                                       MAX_RECORD_BYTES : capacity * 2;
                }
                byte[] grown = new byte[capacity];
                System.arraycopy(data, 0, grown, 0, length);
                data = grown;
            }
            System.arraycopy(value, 0, data, length, value.length);
            length += value.length;
        }

        byte[] toByteArray() {
            byte[] result = new byte[length];
            System.arraycopy(data, 0, result, 0, length);
            return result;
        }
    }
}
