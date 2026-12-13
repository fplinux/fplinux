// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import javax.obex.*;

import java.io.IOException;
import java.util.Calendar;
import java.util.Date;
import java.util.TimeZone;

/**
 * Encoding and validation for public OBEX headers.
 */
final class HeaderCodec {

    private static final long MAX_UNSIGNED_INT = 0xFFFFFFFFL;

    private HeaderCodec() {
    }

    static boolean isDefined(int id) {
        switch (id) {
            case HeaderSet.COUNT:
            case HeaderSet.NAME:
            case HeaderSet.TYPE:
            case HeaderSet.LENGTH:
            case HeaderSet.TIME_ISO_8601:
            case HeaderSet.TIME_4_BYTE:
            case HeaderSet.DESCRIPTION:
            case HeaderSet.TARGET:
            case HeaderSet.HTTP:
            case HeaderSet.WHO:
            case HeaderSet.OBJECT_CLASS:
            case HeaderSet.APPLICATION_PARAMETER:
                return true;
            default:
                return false;
        }
    }

    static boolean isUserDefined(int id) {
        return (id >= 0x30 && id <= 0x3F)
                || (id >= 0x70 && id <= 0x7F)
                || (id >= 0xB0 && id <= 0xBF)
                || (id >= 0xF0 && id <= 0xFF);
    }

    static boolean isPublic(int id) {
        return isDefined(id) || isUserDefined(id);
    }

    static void validateHeaderId(int id) {
        if (!isPublic(id)) {
            throw new IllegalArgumentException("invalid OBEX header: 0x"
                    + Integer.toHexString(id));
        }
    }

    static Object prepareValue(int id, Object value) {
        validateHeaderId(id);
        if (isDefined(id)) {
            switch (id) {
                case HeaderSet.COUNT:
                case HeaderSet.LENGTH:
                    return checkUnsignedLong(value, id);
                case HeaderSet.NAME:
                case HeaderSet.DESCRIPTION:
                    return checkUnicodeString(value, id);
                case HeaderSet.TYPE:
                    return checkAsciiString(value, id);
                case HeaderSet.TIME_ISO_8601:
                    return checkCalendar(value, id, false);
                case HeaderSet.TIME_4_BYTE:
                    return checkCalendar(value, id, true);
                case HeaderSet.TARGET:
                case HeaderSet.HTTP:
                case HeaderSet.WHO:
                case HeaderSet.OBJECT_CLASS:
                case HeaderSet.APPLICATION_PARAMETER:
                    return checkBytes(value, id);
                default:
                    throw new IllegalArgumentException("invalid header");
            }
        }
        if (id >= 0x30 && id <= 0x3F) {
            return checkUnicodeString(value, id);
        }
        if (id >= 0x70 && id <= 0x7F) {
            return checkBytes(value, id);
        }
        if (id >= 0xB0 && id <= 0xBF) {
            if (!(value instanceof Byte)) {
                throw wrongType(id, "java.lang.Byte");
            }
            return value;
        }
        if (id >= 0xF0 && id <= 0xFF) {
            return checkUnsignedLong(value, id);
        }
        throw new IllegalArgumentException("invalid OBEX header: 0x"
                + Integer.toHexString(id));
    }

    static Object copyValue(Object value) {
        if (value instanceof byte[]) {
            return cloneBytes((byte[]) value);
        }
        if (value instanceof Calendar) {
            return copyCalendar((Calendar) value);
        }
        return value;
    }

    private static Object checkUnsignedLong(Object value, int id) {
        if (!(value instanceof Long)) {
            throw wrongType(id, "java.lang.Long");
        }
        long number = ((Long) value).longValue();
        if (number < 0L || number > MAX_UNSIGNED_INT) {
            throw new IllegalArgumentException("header 0x"
                    + Integer.toHexString(id)
                    + " is outside 0..4294967295: " + number);
        }
        return value;
    }

    private static Object checkUnicodeString(Object value, int id) {
        if (!(value instanceof String)) {
            throw wrongType(id, "java.lang.String");
        }
        String text = (String) value;
        for (int i = 0; i < text.length(); i++) {
            if (text.charAt(i) == 0) {
                throw new IllegalArgumentException("header 0x"
                        + Integer.toHexString(id)
                        + " contains an embedded NUL");
            }
        }
        return value;
    }

    private static Object checkAsciiString(Object value, int id) {
        if (!(value instanceof String)) {
            throw wrongType(id, "java.lang.String");
        }
        String text = (String) value;
        for (int i = 0; i < text.length(); i++) {
            char c = text.charAt(i);
            if (c < 1 || c > 0x7F) {
                throw new IllegalArgumentException("header 0x"
                        + Integer.toHexString(id)
                        + " requires ASCII text");
            }
        }
        return value;
    }

    private static Object checkCalendar(Object value, int id,
            boolean fourByte) {
        if (!(value instanceof Calendar)) {
            throw wrongType(id, "java.util.Calendar");
        }
        Calendar calendar = copyCalendar((Calendar) value);
        if (fourByte) {
            long millis = calendar.getTime().getTime();
            long seconds = millis / 1000L;
            if (millis < 0L || seconds > MAX_UNSIGNED_INT) {
                throw new IllegalArgumentException("header 0x"
                        + Integer.toHexString(id)
                        + " time is outside the four-byte range");
            }
        } else {
            int year = calendar.get(Calendar.YEAR);
            if (year < 0 || year > 9999) {
                throw new IllegalArgumentException("header 0x"
                        + Integer.toHexString(id)
                        + " year is outside 0000..9999");
            }
        }
        return calendar;
    }

    private static Object checkBytes(Object value, int id) {
        if (!(value instanceof byte[])) {
            throw wrongType(id, "byte[]");
        }
        return cloneBytes((byte[]) value);
    }

    private static IllegalArgumentException wrongType(int id, String expected) {
        return new IllegalArgumentException("header 0x"
                + Integer.toHexString(id) + " requires " + expected);
    }

    static byte[] encodeValue(int id, Object value) throws IOException {
        validateHeaderId(id);
        if (isDefined(id)) {
            switch (id) {
                case HeaderSet.COUNT:
                case HeaderSet.LENGTH:
                    return u32(((Long) value).longValue());
                case HeaderSet.NAME:
                    return nameBytes((String) value);
                case HeaderSet.DESCRIPTION:
                    return unicodeBytes((String) value);
                case HeaderSet.TYPE:
                    return asciiZ((String) value);
                case HeaderSet.TIME_ISO_8601:
                    return asciiFixed(isoTime((Calendar) value));
                case HeaderSet.TIME_4_BYTE:
                    long millis = ((Calendar) value).getTime().getTime();
                    if (millis < 0L) {
                        throw new IOException("four-byte time is before 1970");
                    }
                    return u32(millis / 1000L);
                case HeaderSet.TARGET:
                case HeaderSet.HTTP:
                case HeaderSet.WHO:
                case HeaderSet.OBJECT_CLASS:
                case HeaderSet.APPLICATION_PARAMETER:
                    return cloneBytes((byte[]) value);
                default:
                    throw new IllegalArgumentException("invalid header");
            }
        }
        if (id >= 0x30 && id <= 0x3F) {
            return unicodeBytes((String) value);
        }
        if (id >= 0x70 && id <= 0x7F) {
            return cloneBytes((byte[]) value);
        }
        if (id >= 0xB0 && id <= 0xBF) {
            byte[] out = new byte[1];
            out[0] = ((Byte) value).byteValue();
            return out;
        }
        if (id >= 0xF0 && id <= 0xFF) {
            return u32(((Long) value).longValue());
        }
        throw new IllegalArgumentException("invalid OBEX header: 0x"
                + Integer.toHexString(id));
    }

    static Object decodeValue(int id, byte[] value) throws IOException {
        validateHeaderId(id);
        if (isDefined(id)) {
            switch (id) {
                case HeaderSet.COUNT:
                case HeaderSet.LENGTH:
                    return new Long(u32Value(value, id));
                case HeaderSet.NAME:
                    return decodeName(value);
                case HeaderSet.DESCRIPTION:
                    return decodeUnicodeTerminated(value);
                case HeaderSet.TYPE:
                    return decodeType(value);
                case HeaderSet.TIME_ISO_8601:
                    return parseIsoTime(value);
                case HeaderSet.TIME_4_BYTE:
                    return calendarFromSeconds(u32Value(value, id));
                case HeaderSet.TARGET:
                case HeaderSet.HTTP:
                case HeaderSet.WHO:
                case HeaderSet.OBJECT_CLASS:
                case HeaderSet.APPLICATION_PARAMETER:
                    return cloneBytes(value);
                default:
                    throw new IllegalArgumentException("invalid header");
            }
        }
        if (id >= 0x30 && id <= 0x3F) {
            return decodeUnicodeTerminated(value);
        }
        if (id >= 0x70 && id <= 0x7F) {
            return cloneBytes(value);
        }
        if (id >= 0xB0 && id <= 0xBF) {
            if (value.length != 1) {
                throw new IOException("header 0x" + Integer.toHexString(id)
                        + " must contain one byte");
            }
            return new Byte(value[0]);
        }
        if (id >= 0xF0 && id <= 0xFF) {
            return new Long(u32Value(value, id));
        }
        throw new IllegalArgumentException("invalid OBEX header: 0x"
                + Integer.toHexString(id));
    }

    /*
     * IrOBEX 1.2 section 2.2.2 defines an empty Name header as length 3,
     * with no value bytes, distinct from an absent header.
     */
    static byte[] nameBytes(String text) throws IOException {
        if (text.length() == 0) {
            return new byte[0];
        }
        return unicodeBytes(text);
    }

    static byte[] unicodeBytes(String text) throws IOException {
        int length = text.length();
        long total = 2L * length + 2L;
        if (total > 0xFFFFL) {
            throw new ObexHeaderSizeException("Unicode header is too large");
        }
        byte[] out = new byte[(int) total];
        for (int i = 0; i < length; i++) {
            char c = text.charAt(i);
            if (c == 0) {
                throw new IOException("Unicode header contains NUL");
            }
            out[i * 2] = (byte) (c >> 8);
            out[i * 2 + 1] = (byte) c;
        }
        out[length * 2] = 0;
        out[length * 2 + 1] = 0;
        return out;
    }

    private static String decodeName(byte[] value) throws IOException {
        if (value.length == 0) {
            return "";
        }
        if (value.length < 4 || (value.length & 1) != 0) {
            throw new IOException("Name header has an invalid empty or "
                    + "nonempty length");
        }
        if (value[value.length - 2] != 0 || value[value.length - 1] != 0) {
            throw new IOException("Name header is not null-terminated");
        }
        for (int i = 0; i < value.length - 2; i += 2) {
            if (value[i] == 0 && value[i + 1] == 0) {
                throw new IOException("Name header has an unexpected suffix");
            }
        }
        return decodeUnicodeChars(value, value.length - 2);
    }

    private static String decodeUnicodeTerminated(byte[] value)
            throws IOException {
        if (value.length < 2 || (value.length & 1) != 0) {
            throw new IOException("Unicode header has an invalid length");
        }
        if (value[value.length - 2] != 0 || value[value.length - 1] != 0) {
            throw new IOException("Unicode header is not null-terminated");
        }
        for (int i = 0; i < value.length - 2; i += 2) {
            if (value[i] == 0 && value[i + 1] == 0) {
                throw new IOException("Unicode header has an unexpected suffix");
            }
        }
        return decodeUnicodeChars(value, value.length - 2);
    }

    private static String decodeUnicodeChars(byte[] value, int end) {
        StringBuffer out = new StringBuffer(end / 2);
        for (int i = 0; i < end; i += 2) {
            int c = ((value[i] & 0xFF) << 8) | (value[i + 1] & 0xFF);
            out.append((char) c);
        }
        return out.toString();
    }

    private static byte[] asciiZ(String text) throws IOException {
        for (int i = 0; i < text.length(); i++) {
            char c = text.charAt(i);
            if (c < 1 || c > 0x7F) {
                throw new IOException("ASCII header contains a non-ASCII byte");
            }
        }
        long total = (long) text.length() + 1L;
        if (total > 0xFFFFL) {
            throw new ObexHeaderSizeException("ASCII header is too large");
        }
        byte[] out = new byte[(int) total];
        for (int i = 0; i < text.length(); i++) {
            out[i] = (byte) text.charAt(i);
        }
        out[text.length()] = 0;
        return out;
    }

    private static byte[] asciiFixed(String text) throws IOException {
        byte[] out = new byte[text.length()];
        for (int i = 0; i < text.length(); i++) {
            char c = text.charAt(i);
            if (c < 1 || c > 0x7F) {
                throw new IOException("ASCII header contains a non-ASCII byte");
            }
            out[i] = (byte) c;
        }
        return out;
    }

    private static String decodeType(byte[] value) throws IOException {
        if (value.length < 1 || value[value.length - 1] != 0) {
            throw new IOException("Type header is not null-terminated");
        }
        StringBuffer out = new StringBuffer(value.length - 1);
        for (int i = 0; i < value.length - 1; i++) {
            int c = value[i] & 0xFF;
            if (c == 0) {
                throw new IOException("Type header has an unexpected suffix");
            }
            if (c > 0x7F) {
                throw new IOException("Type header contains a non-ASCII byte");
            }
            out.append((char) c);
        }
        return out.toString();
    }

    private static byte[] u32(long value) throws IOException {
        if (value < 0L || value > MAX_UNSIGNED_INT) {
            throw new IOException("four-byte header value out of range");
        }
        byte[] out = new byte[4];
        out[0] = (byte) (value >>> 24);
        out[1] = (byte) (value >>> 16);
        out[2] = (byte) (value >>> 8);
        out[3] = (byte) value;
        return out;
    }

    private static long u32Value(byte[] value, int id) throws IOException {
        if (value.length != 4) {
            throw new IOException("header 0x" + Integer.toHexString(id)
                    + " must contain four bytes");
        }
        return ((long) (value[0] & 0xFF) << 24)
                | ((long) (value[1] & 0xFF) << 16)
                | ((long) (value[2] & 0xFF) << 8)
                | (value[3] & 0xFF);
    }

    static Calendar calendarFromSeconds(long seconds) {
        Calendar calendar = Calendar.getInstance(TimeZone.getTimeZone("UTC"));
        calendar.setTime(new Date(seconds * 1000L));
        return calendar;
    }

    private static Calendar copyCalendar(Calendar source) {
        Calendar copy = Calendar.getInstance(source.getTimeZone());
        copy.setTime(source.getTime());
        return copy;
    }

    private static String isoTime(Calendar source) throws IOException {
        Calendar calendar = Calendar.getInstance(TimeZone.getTimeZone("UTC"));
        calendar.setTime(source.getTime());
        int year = calendar.get(Calendar.YEAR);
        if (year < 0 || year > 9999) {
            throw new IOException("ISO time year out of range");
        }
        StringBuffer out = new StringBuffer(16);
        appendPadded(out, year, 4);
        appendPadded(out, calendar.get(Calendar.MONTH) + 1, 2);
        appendPadded(out, calendar.get(Calendar.DAY_OF_MONTH), 2);
        out.append('T');
        appendPadded(out, calendar.get(Calendar.HOUR_OF_DAY), 2);
        appendPadded(out, calendar.get(Calendar.MINUTE), 2);
        appendPadded(out, calendar.get(Calendar.SECOND), 2);
        out.append('Z');
        return out.toString();
    }

    private static void appendPadded(StringBuffer out, int value, int width) {
        String text = Integer.toString(value);
        for (int i = text.length(); i < width; i++) {
            out.append('0');
        }
        out.append(text);
    }

    private static Calendar parseIsoTime(byte[] value) throws IOException {
        int length = value.length;
        while (length > 0 && value[length - 1] == 0) {
            length--;
        }
        if (length != 15 && length != 16) {
            throw new IOException("ISO time header has invalid length");
        }
        boolean zulu = length == 16 && value[15] == 'Z';
        if (length == 16 && !zulu) {
            throw new IOException("ISO time header must end with Z or be 15 bytes");
        }
        if (value[8] != 'T') {
            throw new IOException("ISO time header is missing T");
        }
        int year = parseDigits(value, 0, 4);
        int month = parseDigits(value, 4, 2);
        int day = parseDigits(value, 6, 2);
        int hour = parseDigits(value, 9, 2);
        int minute = parseDigits(value, 11, 2);
        int second = parseDigits(value, 13, 2);
        if (month < 1 || month > 12 || day < 1
                || day > daysInMonth(year, month)
                || hour < 0 || hour > 23 || minute < 0 || minute > 59
                || second < 0 || second > 59) {
            throw new IOException("ISO time header has an invalid field");
        }
        Calendar calendar = zulu
                ? Calendar.getInstance(TimeZone.getTimeZone("UTC"))
                : Calendar.getInstance();
        calendar.set(Calendar.YEAR, year);
        calendar.set(Calendar.MONTH, month - 1);
        calendar.set(Calendar.DAY_OF_MONTH, day);
        calendar.set(Calendar.HOUR_OF_DAY, hour);
        calendar.set(Calendar.MINUTE, minute);
        calendar.set(Calendar.SECOND, second);
        calendar.set(Calendar.MILLISECOND, 0);
        return calendar;
    }

    private static int daysInMonth(int year, int month) {
        switch (month) {
            case 2:
                return isLeapYear(year) ? 29 : 28;
            case 4:
            case 6:
            case 9:
            case 11:
                return 30;
            default:
                return 31;
        }
    }

    private static boolean isLeapYear(int year) {
        return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    }

    private static int parseDigits(byte[] value, int offset, int count)
            throws IOException {
        int out = 0;
        for (int i = 0; i < count; i++) {
            int c = value[offset + i];
            if (c < '0' || c > '9') {
                throw new IOException("ISO time header contains a non-digit");
            }
            out = out * 10 + (c - '0');
        }
        return out;
    }

    static byte[] cloneBytes(byte[] value) {
        byte[] out = new byte[value.length];
        System.arraycopy(value, 0, out, 0, value.length);
        return out;
    }
}
