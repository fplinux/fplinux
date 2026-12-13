// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.Vector;

/**
 * Minimal independent OBEX request reader and response writer for the
 * client-operation tests. It works on the bytes actually exchanged and does
 * not call the production packet codec.
 */
final class TestWire {

    static final int CONNECTION_ID = 0xCB;
    static final int TARGET = 0x46;
    static final int AUTH_CHALLENGE = 0x4D;
    static final int AUTH_RESPONSE = 0x4E;
    static final int BODY = 0x48;
    static final int END_OF_BODY = 0x49;

    private TestWire() {
    }

    static final class Packet {
        final int code;
        final int declaredLength;
        final Vector headers = new Vector();

        Packet(int code, int declaredLength) {
            this.code = code;
            this.declaredLength = declaredLength;
        }

        Header header(int id) {
            for (int i = 0; i < headers.size(); i++) {
                Header header = (Header) headers.elementAt(i);
                if (header.id == id) {
                    return header;
                }
            }
            return null;
        }

        boolean has(int id) {
            return header(id) != null;
        }

        int firstHeaderId() {
            return headers.size() == 0
                    ? -1 : ((Header) headers.elementAt(0)).id;
        }
    }

    static final class Header {
        final int id;
        final byte[] value;

        Header(int id, byte[] value) {
            this.id = id;
            this.value = value;
        }
    }

    static Packet readRequest(InputStream input) throws IOException {
        int first = input.read();
        if (first < 0) {
            return null;
        }
        int high = readByte(input);
        int low = readByte(input);
        int declared = (high << 8) | low;
        if (declared < 3) {
            throw new IOException("declared length " + declared);
        }
        byte[] rest = new byte[declared - 3];
        readFully(input, rest);
        Packet packet = new Packet(first & 0xFF, declared);
        int position = packet.code == 0x80 ? 4 : packet.code == 0x85 ? 2 : 0;
        while (position < rest.length) {
            int id = rest[position] & 0xFF;
            int type = id & 0xC0;
            byte[] value;
            if (type == 0x80) {
                if (position + 2 > rest.length) {
                    throw new IOException("truncated one-byte header");
                }
                value = new byte[] { rest[position + 1] };
                position += 2;
            } else if (type == 0xC0) {
                if (position + 5 > rest.length) {
                    throw new IOException("truncated four-byte header");
                }
                value = new byte[] {
                    rest[position + 1], rest[position + 2],
                    rest[position + 3], rest[position + 4]
                };
                position += 5;
            } else {
                if (position + 3 > rest.length) {
                    throw new IOException("truncated header");
                }
                int length = ((rest[position + 1] & 0xFF) << 8)
                        | (rest[position + 2] & 0xFF);
                if (length < 3 || position + length > rest.length) {
                    throw new IOException("bad header length " + length);
                }
                value = new byte[length - 3];
                System.arraycopy(rest, position + 3, value, 0,
                        value.length);
                position += length;
            }
            packet.headers.addElement(new Header(id, value));
        }
        return packet;
    }

    static void writeConnectResponse(OutputStream output, int code, int max,
            long connectionId) throws IOException {
        Vector headers = new Vector();
        headers.addElement(header(CONNECTION_ID, u32(connectionId)));
        writePacket(output, code, new byte[] {
            (byte) 0x10, 0, (byte) (max >> 8), (byte) max
        }, headers);
    }

    static void writeResponse(OutputStream output, int code)
            throws IOException {
        writePacket(output, code, null, new Vector());
    }

    static void writeResponse(OutputStream output, int code, Header header)
            throws IOException {
        Vector headers = new Vector();
        if (header != null) {
            headers.addElement(header(header.id, header.value));
        }
        writePacket(output, code, null, headers);
    }

    static void writePacket(OutputStream output, int code, byte[] fixed,
            Vector headers) throws IOException {
        int total = 3 + (fixed == null ? 0 : fixed.length);
        for (int i = 0; i < headers.size(); i++) {
            total += ((byte[]) headers.elementAt(i)).length;
        }
        ByteArrayOutputStream body = new ByteArrayOutputStream();
        if (fixed != null) {
            body.write(fixed, 0, fixed.length);
        }
        for (int i = 0; i < headers.size(); i++) {
            byte[] encoded = (byte[]) headers.elementAt(i);
            body.write(encoded, 0, encoded.length);
        }
        byte[] bytes = body.toByteArray();
        output.write(code);
        output.write((total >> 8) & 0xFF);
        output.write(total & 0xFF);
        output.write(bytes, 0, bytes.length);
        output.flush();
    }

    static byte[] header(int id, byte[] value) throws IOException {
        int type = id & 0xC0;
        if (type == 0x80) {
            if (value.length != 1) {
                throw new IOException("bad one-byte header");
            }
            return new byte[] { (byte) id, value[0] };
        }
        if (type == 0xC0) {
            if (value.length != 4) {
                throw new IOException("bad four-byte header");
            }
            return new byte[] {
                (byte) id, value[0], value[1], value[2], value[3]
            };
        }
        int total = value.length + 3;
        byte[] out = new byte[total];
        out[0] = (byte) id;
        out[1] = (byte) (total >> 8);
        out[2] = (byte) total;
        System.arraycopy(value, 0, out, 3, value.length);
        return out;
    }

    static Header headerObject(int id, byte[] value) {
        return new Header(id, value);
    }

    static byte[] u32(long value) {
        return new byte[] {
            (byte) (value >>> 24), (byte) (value >>> 16),
            (byte) (value >>> 8), (byte) value
        };
    }

    static byte[] bodyOf(Packet packet) {
        ByteArrayOutputStream result = new ByteArrayOutputStream();
        for (int i = 0; i < packet.headers.size(); i++) {
            Header header = (Header) packet.headers.elementAt(i);
            if (header.id == BODY || header.id == END_OF_BODY) {
                result.write(header.value, 0, header.value.length);
            }
        }
        return result.toByteArray();
    }

    static boolean hasBody(Packet packet) {
        return packet.has(BODY) || packet.has(END_OF_BODY);
    }

    static boolean hasEndOfBody(Packet packet) {
        return packet.has(END_OF_BODY);
    }

    static int bodyHeaderCount(Packet packet) {
        int count = 0;
        for (int i = 0; i < packet.headers.size(); i++) {
            int id = ((Header) packet.headers.elementAt(i)).id;
            if (id == BODY || id == END_OF_BODY) {
                count++;
            }
        }
        return count;
    }

    static String textHeader(Packet packet, int id) {
        Header header = packet.header(id);
        if (header == null) {
            return null;
        }
        StringBuffer text = new StringBuffer();
        for (int i = 0; i < header.value.length; i++) {
            if (header.value[i] != 0) {
                text.append((char) header.value[i]);
            }
        }
        return text.toString();
    }

    static byte[] payload(int length, int seed) {
        byte[] data = new byte[length];
        for (int i = 0; i < length; i++) {
            data[i] = (byte) ((seed + i) & 0xFF);
        }
        return data;
    }

    static byte[] readAll(InputStream input) throws IOException {
        ByteArrayOutputStream result = new ByteArrayOutputStream();
        byte[] buffer = new byte[64];
        int count;
        while ((count = input.read(buffer)) != -1) {
            result.write(buffer, 0, count);
        }
        return result.toByteArray();
    }

    static boolean same(byte[] left, byte[] right) {
        if (left == null || right == null || left.length != right.length) {
            return false;
        }
        for (int i = 0; i < left.length; i++) {
            if (left[i] != right[i]) {
                return false;
            }
        }
        return true;
    }

    private static int readByte(InputStream input) throws IOException {
        int value = input.read();
        if (value < 0) {
            throw new IOException("truncated packet");
        }
        return value;
    }

    private static void readFully(InputStream input, byte[] out)
            throws IOException {
        int done = 0;
        while (done < out.length) {
            int count = input.read(out, done, out.length - done);
            if (count < 0) {
                throw new IOException("truncated packet");
            }
            if (count == 0) {
                int next = input.read();
                if (next < 0) {
                    throw new IOException("truncated packet");
                }
                out[done++] = (byte) next;
            } else {
                done += count;
            }
        }
    }
}
