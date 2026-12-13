// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth.sdp.remote;

import java.io.UnsupportedEncodingException;
import javax.bluetooth.DataElement;
import javax.bluetooth.RemoteDevice;
import javax.bluetooth.UUID;
import org.fplinux.phoneme.bluetooth.sdp.RemoteAttributes;
import org.fplinux.phoneme.bluetooth.sdp.ServiceRecordImpl;
import org.fplinux.phoneme.bluetooth.sdp.SpecificRecordBackend;

/**
 * Maps the reviewed C backend's canonical {@code sdp_client_value} indexes
 * into ordinary JSR-82 {@link DataElement} trees and remote
 * {@link ServiceRecordImpl} snapshots.
 *
 * <p>This class is deliberately a mapper, not a parser.  It receives the
 * indexes already produced by {@code sdp_client_backend.c}: a raw attribute
 * byte buffer, a flat value array, per-record attribute ranges and the
 * record handle.  It never reads SDP packet bytes and never guesses a type
 * from wire context.  The C parser remains the single SDP parser.</p>
 *
 * <p>The value field names and meanings follow {@code struct
 * sdp_client_value}: {@code type}, {@code sizeIndex}, {@code booleanValue},
 * {@code integerValid}, {@code integer}, {@code offset}, {@code length},
 * {@code firstChild}, {@code childCount} and {@code nextSibling}.  Sequence
 * and alternative children are traversed only through
 * {@code firstChild}/{@code nextSibling}; the flat array order is never
 * treated as the child order.  {@code NO_INDEX} is the C {@code 0xffff}
 * sentinel.</p>
 */
public final class SdpValueMapper {
    public static final int NO_INDEX = 0xFFFF;

    public static final int DE_NIL = 0;
    public static final int DE_UINT = 1;
    public static final int DE_SINT = 2;
    public static final int DE_UUID = 3;
    public static final int DE_TEXT = 4;
    public static final int DE_BOOL = 5;
    public static final int DE_SEQ = 6;
    public static final int DE_ALT = 7;
    public static final int DE_URL = 8;

    private static final int MAX_DEPTH = 16;
    private static final int MAX_ATTRIBUTE_ID = 0xFFFF;
    private static final int LANGUAGE_BASE_MIN = 0x0100;
    private static final int LANGUAGE_BASE_MAX = 0x01FF;
    private static final int LANGUAGE_PAIR_BYTES = 4;
    private static final int MIB_US_ASCII = 3;
    private static final int MIB_ISO_8859_1 = 4;
    private static final int MIB_UTF_8 = 106;
    private static final String ENCODING_US_ASCII = "US-ASCII";
    private static final String ENCODING_UTF_8 = "UTF-8";
    private static final String ENCODING_ISO_8859_1 = "ISO-8859-1";

    private SdpValueMapper() {
    }

    /** One canonical {@code sdp_client_value}. */
    public static final class Value {
        public final int type;
        public final int sizeIndex;
        public final boolean booleanValue;
        public final boolean integerValid;
        public final long integer;
        public final int offset;
        public final int length;
        public final int firstChild;
        public final int childCount;
        public final int nextSibling;

        public Value(int type, int sizeIndex, boolean booleanValue,
                boolean integerValid, long integer, int offset, int length,
                int firstChild, int childCount, int nextSibling) {
            this.type = type;
            this.sizeIndex = sizeIndex;
            this.booleanValue = booleanValue;
            this.integerValid = integerValid;
            this.integer = integer;
            this.offset = offset;
            this.length = length;
            this.firstChild = firstChild;
            this.childCount = childCount;
            this.nextSibling = nextSibling;
        }
    }

    /**
     * Immutable language-base table with MIBenum values stored as numbers.
     * Charset selection is lazy: an unsupported advertised encoding is only
     * an error when an actual returned STRING uses that base+0/+1/+2.
     */
    public static final class LanguageContext {
        public static final LanguageContext EMPTY =
                new LanguageContext(new int[0], new int[0]);

        private final int[] bases;
        private final int[] mibs;

        private LanguageContext(int[] bases, int[] mibs) {
            this.bases = new int[bases.length];
            this.mibs = new int[mibs.length];
            System.arraycopy(bases, 0, this.bases, 0, bases.length);
            System.arraycopy(mibs, 0, this.mibs, 0, mibs.length);
        }

        public LanguageContext copy() {
            return new LanguageContext(bases, mibs);
        }

        public int size() {
            return bases.length;
        }

        public int baseAt(int index) {
            return bases[index];
        }

        public int mibAt(int index) {
            return mibs[index];
        }

        /**
         * MIBenum for an exact assigned universal attribute base+0/+1/+2,
         * or -1 for default UTF-8.  No broad base-range alias is applied.
         */
        public int mibFor(int attributeId) {
            if (attributeId < LANGUAGE_BASE_MIN
                    || attributeId > LANGUAGE_BASE_MAX) {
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

    /** One canonical {@code sdp_client_attr}. */
    public static final class Attribute {
        public final int id;
        public final int valueIndex;

        public Attribute(int id, int valueIndex) {
            this.id = id;
            this.valueIndex = valueIndex;
        }
    }

    /**
     * One canonical {@code sdp_client_record}. {@code language} is the native
     * compact MIBenum/base-pair table and never a wire SDP fragment. It is
     * null when the response had no language base.
     */
    public static final class Record {
        public final int handle;
        public final boolean handlePresent;
        public final int rawOffset;
        public final int rawLength;
        public final int attrStart;
        public final int attrCount;
        public final byte[] language;

        public Record(int handle, boolean handlePresent, int rawOffset,
                int rawLength, int attrStart, int attrCount,
                byte[] language) {
            this.handle = handle;
            this.handlePresent = handlePresent;
            this.rawOffset = rawOffset;
            this.rawLength = rawLength;
            this.attrStart = attrStart;
            this.attrCount = attrCount;
            this.language = language;
        }
    }

    /**
     * A complete canonical {@code sdp_client_result} view.  The arrays are
     * caller-owned; the mapper reads them immediately and the model deep
     * copies every resulting value before the record is returned.
     */
    public static final class Result {
        public final byte[] raw;
        public final Value[] values;
        public final Attribute[] attrs;
        public final Record[] records;

        public Result(byte[] raw, Value[] values, Attribute[] attrs,
                Record[] records) {
            if (raw == null) {
                throw new NullPointerException("raw");
            }
            if (values == null) {
                throw new NullPointerException("values");
            }
            if (attrs == null) {
                throw new NullPointerException("attrs");
            }
            if (records == null) {
                throw new NullPointerException("records");
            }
            this.raw = raw;
            this.values = values;
            this.attrs = attrs;
            this.records = records;
        }
    }

    /**
     * Builds a remote search record.  A search record must carry a real
     * attribute 0x0000; the mapper rejects a record without that identity.
     */
    /**
     * Snapshot-only search record.  It has no specific-record backend, so a
     * later populateRecord() reports IOException rather than pretending to
     * have contacted the peer.  The product bridge must use the overload that
     * injects its real backend and declared retrieval limit.
     */
    public static ServiceRecordImpl searchRecord(RemoteDevice host,
            Result result, int recordIndex) {
        return remoteRecord(host, result, recordIndex, -1, false, null,
                ServiceRecordImpl.DEFAULT_MAX_RETRIEVABLE_ATTRIBUTES);
    }

    /**
     * Builds the exact search-returned remote record with the caller's
     * specific-record backend and declared attribute-retrieval limit.
     */
    public static ServiceRecordImpl searchRecord(RemoteDevice host,
            Result result, int recordIndex, SpecificRecordBackend backend,
            int maxRetrievableAttributes) {
        return remoteRecord(host, result, recordIndex, -1, false, backend,
                maxRetrievableAttributes);
    }

    /**
     * Contextual search record.  The initial language table comes from this
     * search response; populate responses without 0x0006 inherit it.  The
     * wrapper replaces the table only after a successful merge.
     */
    public static RemoteServiceRecord contextualSearchRecord(RemoteDevice host,
            Result result, int recordIndex, ContextualBackend backend,
            int maxRetrievableAttributes) {
        if (backend == null) {
            throw new NullPointerException("backend");
        }
        LanguageContext initial = languageContext(result, recordIndex);
        if (initial == null) {
            initial = LanguageContext.EMPTY;
        }
        backend.setContext(initial);
        ServiceRecordImpl delegate = remoteRecord(host, result, recordIndex,
                -1, false, backend, maxRetrievableAttributes);
        return new RemoteServiceRecord(delegate, backend);
    }

    /**
     * Snapshot-only specific record.  The requested handle remains the
     * identity even when the response omitted 0x0000; populateRecord() throws
     * IOException without a backend.
     */
    public static ServiceRecordImpl specificRecord(RemoteDevice host,
            long handle, Result result, int recordIndex) {
        if (handle < 0 || handle > 0xFFFFFFFFL) {
            throw new IllegalArgumentException("record handle");
        }
        return remoteRecord(host, result, recordIndex, handle, true, null,
                ServiceRecordImpl.DEFAULT_MAX_RETRIEVABLE_ATTRIBUTES);
    }

    /** Specific record with an injected backend and retrieval limit. */
    public static ServiceRecordImpl specificRecord(RemoteDevice host,
            long handle, Result result, int recordIndex,
            SpecificRecordBackend backend, int maxRetrievableAttributes) {
        if (handle < 0 || handle > 0xFFFFFFFFL) {
            throw new IllegalArgumentException("record handle");
        }
        return remoteRecord(host, result, recordIndex, handle, true, backend,
                maxRetrievableAttributes);
    }

    /**
     * Converts one canonical record's attribute range into the model's
     * {@link RemoteAttributes} transfer value.  This is also the natural
     * bridge for a specific-record backend.
     */
    public static RemoteAttributes attributes(Result result, int recordIndex) {
        return attributes(result, recordIndex, null, null);
    }

    /** All returned attributes, using inherited context only if 0x0006 is absent. */
    public static RemoteAttributes attributes(Result result, int recordIndex,
            LanguageContext inherited) {
        return attributes(result, recordIndex, inherited, null);
    }

    /**
     * Maps only the requested attribute IDs (or all when requested is null).
     * A fresh 0x0006 in this response wins for this mapping; otherwise the
     * caller's inherited context is used.  Unrequested text is not decoded,
     * so an unused unsupported advertised encoding cannot fail the response.
     */
    public static RemoteAttributes attributes(Result result, int recordIndex,
            LanguageContext inherited, int[] requested) {
        if (result == null) {
            throw new NullPointerException("result");
        }
        if (recordIndex < 0 || recordIndex >= result.records.length) {
            throw new IllegalArgumentException("record index");
        }
        Record record = result.records[recordIndex];
        if (record.attrStart < 0 || record.attrCount < 0
                || record.attrStart > result.attrs.length
                || record.attrCount > result.attrs.length - record.attrStart) {
            throw new IllegalArgumentException("attribute range");
        }
        LanguageContext fresh = languageContext(record);
        LanguageContext language = fresh != null ? fresh : inherited;
        if (language == null) {
            language = LanguageContext.EMPTY;
        }
        int[] ids = new int[record.attrCount];
        DataElement[] values = new DataElement[record.attrCount];
        boolean[] visiting = new boolean[result.values.length];
        int used = 0;
        for (int i = 0; i < record.attrCount; i++) {
            Attribute attribute = result.attrs[record.attrStart + i];
            if (attribute.id < 0 || attribute.id > MAX_ATTRIBUTE_ID) {
                throw new IllegalArgumentException("attribute id");
            }
            if (requested != null && !contains(requested, attribute.id)) {
                continue;
            }
            if (attribute.valueIndex < 0
                    || attribute.valueIndex >= result.values.length) {
                throw new IllegalArgumentException("attribute value index");
            }
            int mib = language.mibFor(attribute.id);
            if (mib < 0) {
                mib = MIB_UTF_8;
            }
            DataElement value = value(result, attribute.valueIndex,
                    visiting, 0, mib);
            if (attribute.id == 0x0000
                    && value.getDataType() != DataElement.U_INT_4) {
                throw new IllegalArgumentException("service record handle type");
            }
            ids[used] = attribute.id;
            values[used] = value;
            used++;
        }
        if (used == ids.length) {
            return new RemoteAttributes(ids, values);
        }
        int[] usedIDs = new int[used];
        DataElement[] usedValues = new DataElement[used];
        System.arraycopy(ids, 0, usedIDs, 0, used);
        System.arraycopy(values, 0, usedValues, 0, used);
        return new RemoteAttributes(usedIDs, usedValues);
    }

    /** Converts one canonical value index into an independent DataElement tree. */
    public static DataElement value(Result result, int index) {
        if (result == null) {
            throw new NullPointerException("result");
        }
        return value(result, index, new boolean[result.values.length], 0,
                MIB_UTF_8);
    }

    private static ServiceRecordImpl remoteRecord(RemoteDevice host,
            Result result, int recordIndex, long expectedHandle,
            boolean specific, SpecificRecordBackend backend,
            int maxRetrievableAttributes) {
        if (host == null) {
            throw new NullPointerException("host");
        }
        if (result == null) {
            throw new NullPointerException("result");
        }
        if (recordIndex < 0 || recordIndex >= result.records.length) {
            throw new IllegalArgumentException("record index");
        }
        if (maxRetrievableAttributes <= 0) {
            throw new IllegalArgumentException("attribute retrieval limit");
        }
        Record record = result.records[recordIndex];
        long handle;
        if (specific) {
            if (record.handlePresent
                    && (record.handle & 0xFFFFFFFFL) != expectedHandle) {
                throw new IllegalArgumentException("record handle mismatch");
            }
            handle = expectedHandle;
        } else {
            if (!record.handlePresent) {
                throw new IllegalArgumentException("search record without handle");
            }
            handle = record.handle & 0xFFFFFFFFL;
        }
        RemoteAttributes attributes = attributes(result, recordIndex);
        ServiceRecordImpl serviceRecord = ServiceRecordImpl.createRemote(host,
                handle, backend, maxRetrievableAttributes);
        serviceRecord.loadAttributes(attributes);
        return serviceRecord;
    }

    private static DataElement value(Result result, int index,
            boolean[] visiting, int depth, int mib) {
        if (index < 0 || index >= result.values.length) {
            throw new IllegalArgumentException("value index");
        }
        if (depth > MAX_DEPTH) {
            throw new IllegalArgumentException("value depth");
        }
        if (visiting[index]) {
            throw new IllegalArgumentException("value cycle");
        }
        Value value = result.values[index];
        checkShape(result, value);
        switch (value.type) {
        case DE_NIL:
            return new DataElement(DataElement.NULL);
        case DE_BOOL:
            return new DataElement(value.booleanValue);
        case DE_UINT:
            switch (value.length) {
            case 1:
                return new DataElement(DataElement.U_INT_1, value.integer);
            case 2:
                return new DataElement(DataElement.U_INT_2, value.integer);
            case 4:
                return new DataElement(DataElement.U_INT_4, value.integer);
            case 8:
                return new DataElement(DataElement.U_INT_8, bytes(result, value));
            case 16:
                return new DataElement(DataElement.U_INT_16, bytes(result, value));
            default:
                throw new IllegalArgumentException("uint length");
            }
        case DE_SINT:
            switch (value.length) {
            case 1:
                return new DataElement(DataElement.INT_1, value.integer);
            case 2:
                return new DataElement(DataElement.INT_2, value.integer);
            case 4:
                return new DataElement(DataElement.INT_4, value.integer);
            case 8:
                return new DataElement(DataElement.INT_8, value.integer);
            case 16:
                return new DataElement(DataElement.INT_16, bytes(result, value));
            default:
                throw new IllegalArgumentException("sint length");
            }
        case DE_UUID:
            return new DataElement(DataElement.UUID, uuid(result, value));
        case DE_TEXT:
            return new DataElement(DataElement.STRING,
                    text(result, value, mib));
        case DE_URL:
            /* URL is not a LanguageBase STRING; its SDP text is UTF-8. */
            return new DataElement(DataElement.URL,
                    text(result, value, MIB_UTF_8));
        case DE_SEQ:
        case DE_ALT:
            DataElement sequence = new DataElement(value.type == DE_SEQ
                    ? DataElement.DATSEQ : DataElement.DATALT);
            visiting[index] = true;
            int child = value.firstChild;
            int count = 0;
            while (child != NO_INDEX) {
                if (child < 0 || child >= result.values.length) {
                    throw new IllegalArgumentException("child index");
                }
                sequence.addElement(value(result, child, visiting, depth + 1,
                        mib));
                count++;
                if (count > result.values.length) {
                    throw new IllegalArgumentException("sibling cycle");
                }
                child = result.values[child].nextSibling;
            }
            visiting[index] = false;
            if (count != value.childCount) {
                throw new IllegalArgumentException("child count");
            }
            return sequence;
        default:
            throw new IllegalArgumentException("value type");
        }
    }

    /**
     * Reads the native compact language-base table for one record. The C
     * parser already validated the SDP sequence; this only splits MIBenum and
     * base pairs. There is no language-count limit: the native result bytes
     * bound the table.
     */
    public static LanguageContext languageContext(Result result,
            int recordIndex) {
        if (result == null) {
            throw new NullPointerException("result");
        }
        if (recordIndex < 0 || recordIndex >= result.records.length) {
            throw new IllegalArgumentException("record index");
        }
        return languageContext(result.records[recordIndex]);
    }

    private static LanguageContext languageContext(Record record) {
        byte[] table = record.language;
        if (table == null || table.length == 0) {
            return null;
        }
        if (table.length % LANGUAGE_PAIR_BYTES != 0) {
            throw new IllegalArgumentException("language base table");
        }
        int count = table.length / LANGUAGE_PAIR_BYTES;
        int[] bases = new int[count];
        int[] mibs = new int[count];
        for (int i = 0; i < count; i++) {
            int offset = i * LANGUAGE_PAIR_BYTES;
            int mib = (int) readUnsigned(table, offset, 2);
            int base = (int) readUnsigned(table, offset + 2, 2);
            if (base < LANGUAGE_BASE_MIN || base > LANGUAGE_BASE_MAX) {
                throw new IllegalArgumentException("language base id");
            }
            if (i == 0 && base != LANGUAGE_BASE_MIN) {
                throw new IllegalArgumentException("primary language base");
            }
            bases[i] = base;
            mibs[i] = mib;
        }
        return new LanguageContext(bases, mibs);
    }

    private static void checkShape(Result result, Value value) {
        if (value.type < DE_NIL || value.type > DE_URL) {
            throw new IllegalArgumentException("value type");
        }
        switch (value.type) {
        case DE_NIL:
            requireSize(value, 0, 0);
            requireChildren(value, false);
            break;
        case DE_BOOL:
            requireSize(value, 0, 1);
            requireChildren(value, false);
            break;
        case DE_UINT:
        case DE_SINT:
            switch (value.sizeIndex) {
            case 0:
                requireLength(value, 1);
                requireInteger(value);
                break;
            case 1:
                requireLength(value, 2);
                requireInteger(value);
                break;
            case 2:
                requireLength(value, 4);
                requireInteger(value);
                break;
            case 3:
                requireLength(value, 8);
                requireInteger(value);
                break;
            case 4:
                requireLength(value, 16);
                break;
            default:
                throw new IllegalArgumentException("integer size index");
            }
            requireChildren(value, false);
            if (value.length >= 8) {
                requireRaw(result, value);
            }
            break;
        case DE_UUID:
            switch (value.sizeIndex) {
            case 1:
                requireLength(value, 2);
                break;
            case 2:
                requireLength(value, 4);
                break;
            case 4:
                requireLength(value, 16);
                break;
            default:
                throw new IllegalArgumentException("uuid size index");
            }
            requireChildren(value, false);
            requireRaw(result, value);
            break;
        case DE_TEXT:
        case DE_URL:
            if (value.sizeIndex < 5 || value.sizeIndex > 7) {
                throw new IllegalArgumentException("string size index");
            }
            requireChildren(value, false);
            requireRaw(result, value);
            break;
        case DE_SEQ:
        case DE_ALT:
            if (value.sizeIndex < 5 || value.sizeIndex > 7) {
                throw new IllegalArgumentException("sequence size index");
            }
            if (value.childCount < 0) {
                throw new IllegalArgumentException("child count");
            }
            if (value.childCount == 0 && value.firstChild != NO_INDEX) {
                throw new IllegalArgumentException("empty sequence with child");
            }
            if (value.childCount != 0 && value.firstChild == NO_INDEX) {
                throw new IllegalArgumentException("missing first child");
            }
            break;
        default:
            throw new IllegalArgumentException("value type");
        }
    }

    private static void requireSize(Value value, int sizeIndex, int length) {
        if (value.sizeIndex != sizeIndex || value.length != length) {
            throw new IllegalArgumentException("fixed value shape");
        }
    }

    private static void requireLength(Value value, int length) {
        if (value.length != length) {
            throw new IllegalArgumentException("value length");
        }
    }

    private static void requireInteger(Value value) {
        if (!value.integerValid) {
            throw new IllegalArgumentException("missing integer");
        }
    }

    private static void requireChildren(Value value, boolean allowed) {
        if (!allowed && (value.firstChild != NO_INDEX
                || value.childCount != 0)) {
            throw new IllegalArgumentException("non-sequence children");
        }
    }

    private static void requireRaw(Result result, Value value) {
        if (value.offset < 0 || value.length < 0
                || value.offset > result.raw.length
                || value.length > result.raw.length - value.offset) {
            throw new IllegalArgumentException("raw range");
        }
    }

    private static byte[] bytes(Result result, Value value) {
        requireRaw(result, value);
        byte[] bytes = new byte[value.length];
        System.arraycopy(result.raw, value.offset, bytes, 0, value.length);
        return bytes;
    }

    private static UUID uuid(Result result, Value value) {
        byte[] bytes = bytes(result, value);
        if (bytes.length == 2) {
            return new UUID(readUnsigned(bytes, 0, 2));
        }
        if (bytes.length == 4) {
            return new UUID(readUnsigned(bytes, 0, 4));
        }
        if (bytes.length == 16) {
            return new UUID(hex(bytes, 0, 16), false);
        }
        throw new IllegalArgumentException("uuid length");
    }

    private static String text(Result result, Value value, int mib) {
        byte[] bytes = bytes(result, value);
        if (mib == MIB_US_ASCII) {
            for (int i = 0; i < bytes.length; i++) {
                if ((bytes[i] & 0xFF) > 0x7F) {
                    throw new IllegalArgumentException(
                            "non-ASCII byte in US-ASCII STRING");
                }
            }
        } else if (mib != MIB_ISO_8859_1 && mib != MIB_UTF_8) {
            throw new IllegalArgumentException(
                    "unsupported SDP text encoding MIB " + mib);
        }
        try {
            if (mib == MIB_US_ASCII) {
                return new String(bytes, ENCODING_US_ASCII);
            }
            if (mib == MIB_ISO_8859_1) {
                return new String(bytes, ENCODING_ISO_8859_1);
            }
            return new String(bytes, ENCODING_UTF_8);
        } catch (UnsupportedEncodingException failure) {
            throw new IllegalArgumentException(
                    "unsupported SDP text encoding MIB " + mib);
        }
    }

    private static boolean contains(int[] values, int wanted) {
        for (int i = 0; i < values.length; i++) {
            if (values[i] == wanted) {
                return true;
            }
        }
        return false;
    }

    private static long readUnsigned(byte[] bytes, int offset, int length) {
        long value = 0;
        for (int i = 0; i < length; i++) {
            value = (value << 8) | (bytes[offset + i] & 0xFFL);
        }
        return value;
    }

    private static String hex(byte[] bytes, int offset, int length) {
        String digits = "0123456789" + "abcdef";
        StringBuffer text = new StringBuffer(length * 2);
        for (int i = 0; i < length; i++) {
            int value = bytes[offset + i] & 0xFF;
            text.append(digits.charAt(value >>> 4));
            text.append(digits.charAt(value & 0x0F));
        }
        return text.toString();
    }
}
