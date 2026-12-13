// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import javax.obex.*;

import java.io.IOException;

/**
 * One raw OBEX header: identifier plus the value bytes without framing.
 */
final class ObexHeader {

    static final int BODY = 0x48;
    static final int END_OF_BODY = 0x49;
    static final int AUTH_CHALLENGE = 0x4D;
    static final int AUTH_RESPONSE = 0x4E;
    static final int CONNECTION_ID = 0xCB;

    private final int id;
    private final byte[] value;

    ObexHeader(int id, byte[] value) {
        if (id < 0 || id > 0xFF) {
            throw new IllegalArgumentException("header id out of range");
        }
        if (value == null) {
            throw new NullPointerException("value");
        }
        this.id = id;
        this.value = HeaderCodec.cloneBytes(value);
    }

    int getId() {
        return id;
    }

    byte[] getValue() {
        return HeaderCodec.cloneBytes(value);
    }

    /**
     * Returns the encoded wire length without materializing the header.
     *
     * <p>A length-prefixed value that cannot fit the two-byte OBEX length
     * field reports 65536. That value is larger than any allowed OBEX packet
     * but small enough to keep integer sums from overflowing. Other invalid
     * header values still throw IOException.</p>
     */
    int encodedLength() throws IOException {
        int type = id & 0xC0;
        if (type == 0x80) {
            checkValueLength(1, "one-byte");
            return 2;
        }
        if (type == 0xC0) {
            checkValueLength(4, "four-byte");
            return 5;
        }
        long total = (long) value.length + 3L;
        return total > 0xFFFFL ? 0x10000 : (int) total;
    }

    byte[] encode() throws IOException {
        int total = encodedLength();
        int type = id & 0xC0;
        if (type == 0x80) {
            return new byte[] { (byte) id, value[0] };
        }
        if (type == 0xC0) {
            return new byte[] { (byte) id, value[0], value[1], value[2],
                    value[3] };
        }
        if (total > 0xFFFF) {
            throw new ObexHeaderSizeException("header 0x"
                    + Integer.toHexString(id) + " is too large");
        }
        byte[] out = new byte[total];
        out[0] = (byte) id;
        out[1] = (byte) (total >> 8);
        out[2] = (byte) total;
        System.arraycopy(value, 0, out, 3, value.length);
        return out;
    }

    private void checkValueLength(int expected, String kind)
            throws IOException {
        if (value.length != expected) {
            throw new IOException(kind + " header 0x"
                    + Integer.toHexString(id) + " has "
                    + value.length + " value bytes");
        }
    }
}
