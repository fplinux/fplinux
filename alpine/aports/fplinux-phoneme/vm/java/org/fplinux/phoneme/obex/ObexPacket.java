// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import javax.obex.*;

import java.io.EOFException;
import java.io.IOException;
import java.io.InputStream;
import java.util.Vector;

/**
 * One OBEX packet: operation/response code, fixed fields and raw headers.
 *
 * The codec is transport-independent. It reads and writes bytes only, so a
 * session layer can wrap an ordinary GF StreamConnection without depending on
 * the Bluetooth device package.
 */
final class ObexPacket {

    static final int OP_CONNECT = 0x80;
    static final int OP_DISCONNECT = 0x81;
    static final int OP_PUT = 0x02;
    static final int OP_PUT_FINAL = 0x82;
    static final int OP_GET = 0x03;
    static final int OP_GET_FINAL = 0x83;
    static final int OP_SETPATH = 0x85;
    static final int OP_ABORT = 0xFF;

    private static final int KIND_OTHER = 0;
    private static final int KIND_CONNECT = 1;
    private static final int KIND_SETPATH = 2;

    private final int code;
    private final int kind;
    private final int version;
    private final int flags;
    private final int maxPacket;
    private final int constants;
    private final Vector headers;

    private ObexPacket(int code, int kind, int version, int flags,
            int maxPacket, int constants) {
        if (code < 0 || code > 0xFF) {
            throw new IllegalArgumentException("code out of range");
        }
        if (version < 0 || version > 0xFF || flags < 0 || flags > 0xFF
                || maxPacket < 0 || maxPacket > 0xFFFF
                || constants < 0 || constants > 0xFF) {
            throw new IllegalArgumentException("fixed field out of range");
        }
        this.code = code;
        this.kind = kind;
        this.version = version;
        this.flags = flags;
        this.maxPacket = maxPacket;
        this.constants = constants;
        this.headers = new Vector();
    }

    static ObexPacket connectRequest(int maxPacket, HeaderSetImpl headerSet,
            byte[] challengeNonce) throws IOException {
        requireConnectMax(maxPacket);
        ObexPacket packet = new ObexPacket(OP_CONNECT, KIND_CONNECT, 0x10, 0,
                maxPacket, 0);
        packet.addHeaderSet(headerSet, challengeNonce);
        return packet;
    }

    static ObexPacket connectResponse(int code, int maxPacket,
            HeaderSetImpl headerSet, byte[] challengeNonce) throws IOException {
        requireConnectMax(maxPacket);
        ObexPacket packet = new ObexPacket(code, KIND_CONNECT, 0x10, 0,
                maxPacket, 0);
        packet.addHeaderSet(headerSet, challengeNonce);
        return packet;
    }

    /*
     * IrOBEX/GOEP require an advertised CONNECT maximum of at least 255;
     * this is independent of the seven-byte CONNECT packet length.
     */
    private static void requireConnectMax(int maxPacket) {
        if (maxPacket < 255) {
            throw new IllegalArgumentException("CONNECT maximum packet size "
                    + "must be at least 255");
        }
    }

    static ObexPacket setPathRequest(boolean backup, boolean create,
            HeaderSetImpl headerSet, byte[] challengeNonce) throws IOException {
        int flags = 0;
        if (backup) {
            flags |= 0x01;
        }
        if (!create) {
            flags |= 0x02;
        }
        ObexPacket packet = new ObexPacket(OP_SETPATH, KIND_SETPATH, 0, flags,
                0, 0);
        packet.addHeaderSet(headerSet, challengeNonce);
        return packet;
    }

    static ObexPacket request(int code, HeaderSetImpl headerSet,
            byte[] challengeNonce) throws IOException {
        if (code == OP_CONNECT || code == OP_SETPATH) {
            throw new IllegalArgumentException("use the fixed-field factory");
        }
        ObexPacket packet = new ObexPacket(code, KIND_OTHER, 0, 0, 0, 0);
        packet.addHeaderSet(headerSet, challengeNonce);
        return packet;
    }

    static ObexPacket response(int code, HeaderSetImpl headerSet,
            byte[] challengeNonce) throws IOException {
        ObexPacket packet = new ObexPacket(code, KIND_OTHER, 0, 0, 0, 0);
        packet.addHeaderSet(headerSet, challengeNonce);
        return packet;
    }

    private void addHeaderSet(HeaderSetImpl headerSet, byte[] challengeNonce)
            throws IOException {
        if (headerSet == null) {
            return;
        }
        Vector encoded = headerSet.toObexHeaders(challengeNonce);
        for (int i = 0; i < encoded.size(); i++) {
            addHeader((ObexHeader) encoded.elementAt(i));
        }
    }

    void addHeader(ObexHeader header) {
        headers.addElement(header);
    }

    void addRawHeader(int id, byte[] value) {
        addHeader(new ObexHeader(id, value));
    }

    int getCode() {
        return code;
    }

    int getVersion() {
        return version;
    }

    int getFlags() {
        return flags;
    }

    int getMaxPacket() {
        return maxPacket;
    }

    int getConstants() {
        return constants;
    }

    Vector getHeaders() {
        Vector out = new Vector(headers.size());
        for (int i = 0; i < headers.size(); i++) {
            out.addElement(headers.elementAt(i));
        }
        return out;
    }

    ObexHeader getHeader(int id) {
        for (int i = 0; i < headers.size(); i++) {
            ObexHeader header = (ObexHeader) headers.elementAt(i);
            if (header.getId() == id) {
                return header;
            }
        }
        return null;
    }

    Vector getHeaders(int id) {
        Vector out = new Vector();
        for (int i = 0; i < headers.size(); i++) {
            ObexHeader header = (ObexHeader) headers.elementAt(i);
            if (header.getId() == id) {
                out.addElement(header);
            }
        }
        return out;
    }

    byte[] encode(int limit) throws IOException {
        int fixedLength = kind == KIND_CONNECT ? 4
                : kind == KIND_SETPATH ? 2 : 0;
        int total = 3 + fixedLength;
        for (int i = 0; i < headers.size(); i++) {
            total += ((ObexHeader) headers.elementAt(i)).encode().length;
        }
        if (total > 0xFFFF) {
            throw new IOException("OBEX packet exceeds 65535 bytes");
        }
        if (limit > 0 && total > limit) {
            throw new IOException("OBEX packet " + total
                    + " exceeds maximum " + limit);
        }
        byte[] out = new byte[total];
        out[0] = (byte) code;
        out[1] = (byte) (total >> 8);
        out[2] = (byte) total;
        int position = 3;
        if (kind == KIND_CONNECT) {
            out[position++] = (byte) version;
            out[position++] = (byte) flags;
            out[position++] = (byte) (maxPacket >> 8);
            out[position++] = (byte) maxPacket;
        } else if (kind == KIND_SETPATH) {
            out[position++] = (byte) flags;
            out[position++] = (byte) constants;
        }
        for (int i = 0; i < headers.size(); i++) {
            byte[] encoded = ((ObexHeader) headers.elementAt(i)).encode();
            System.arraycopy(encoded, 0, out, position, encoded.length);
            position += encoded.length;
        }
        return out;
    }

    static ObexPacket read(InputStream in, int maxPacket,
            boolean connectResponse) throws IOException {
        if (maxPacket <= 0) {
            throw new IllegalArgumentException("maxPacket must be positive");
        }
        int first = in.read();
        if (first < 0) {
            return null;
        }
        byte[] head = new byte[3];
        head[0] = (byte) first;
        readFully(in, head, 1, 2);
        int code = head[0] & 0xFF;
        int declared = ((head[1] & 0xFF) << 8) | (head[2] & 0xFF);
        if (declared < 3) {
            throw new ObexWireException("declared length " + declared
                    + " is less than 3");
        }
        if (declared > maxPacket) {
            throw new ObexWireException("declared length " + declared
                    + " exceeds maximum " + maxPacket);
        }
        byte[] raw = new byte[declared];
        raw[0] = head[0];
        raw[1] = head[1];
        raw[2] = head[2];
        readFully(in, raw, 3, declared - 3);

        int kind;
        if (code == OP_CONNECT || connectResponse) {
            kind = KIND_CONNECT;
        } else if (code == OP_SETPATH) {
            kind = KIND_SETPATH;
        } else {
            kind = KIND_OTHER;
        }

        int version = 0;
        int flags = 0;
        int negotiatedMax = 0;
        int constants = 0;
        int position;
        if (kind == KIND_CONNECT) {
            if (declared < 7) {
                throw new ObexWireException("CONNECT length " + declared
                        + " is less than 7");
            }
            version = raw[3] & 0xFF;
            flags = raw[4] & 0xFF;
            negotiatedMax = ((raw[5] & 0xFF) << 8) | (raw[6] & 0xFF);
            if (negotiatedMax < 255) {
                throw new ObexWireException("CONNECT maximum packet size "
                        + negotiatedMax + " is less than 255");
            }
            position = 7;
        } else if (kind == KIND_SETPATH) {
            if (declared < 5) {
                throw new ObexWireException("SETPATH length " + declared
                        + " is less than 5");
            }
            flags = raw[3] & 0xFF;
            constants = raw[4] & 0xFF;
            position = 5;
        } else {
            position = 3;
        }

        ObexPacket packet = new ObexPacket(code, kind, version, flags,
                negotiatedMax, constants);
        while (position < raw.length) {
            int id = raw[position] & 0xFF;
            int type = id & 0xC0;
            byte[] value;
            if (type == 0x80) {
                if (position + 2 > raw.length) {
                    throw new ObexWireException("truncated one-byte header 0x"
                            + Integer.toHexString(id));
                }
                value = new byte[] { raw[position + 1] };
                position += 2;
            } else if (type == 0xC0) {
                if (position + 5 > raw.length) {
                    throw new ObexWireException("truncated four-byte header 0x"
                            + Integer.toHexString(id));
                }
                value = new byte[] { raw[position + 1], raw[position + 2],
                        raw[position + 3], raw[position + 4] };
                position += 5;
            } else {
                if (position + 3 > raw.length) {
                    throw new ObexWireException("truncated header 0x"
                            + Integer.toHexString(id));
                }
                int length = ((raw[position + 1] & 0xFF) << 8)
                        | (raw[position + 2] & 0xFF);
                if (length < 3) {
                    throw new ObexWireException("header 0x"
                            + Integer.toHexString(id) + " length " + length
                            + " is less than 3");
                }
                if (position + length > raw.length) {
                    throw new ObexWireException("header 0x"
                            + Integer.toHexString(id) + " overruns packet");
                }
                value = new byte[length - 3];
                System.arraycopy(raw, position + 3, value, 0, value.length);
                position += length;
            }
            packet.addHeader(new ObexHeader(id, value));
        }
        return packet;
    }

    private static void readFully(InputStream in, byte[] destination,
            int offset, int length) throws IOException {
        int done = 0;
        while (done < length) {
            int count = in.read(destination, offset + done, length - done);
            if (count < 0) {
                throw new EOFException("stream ended after " + done + " of "
                        + length + " bytes");
            }
            if (count == 0) {
                int next = in.read();
                if (next < 0) {
                    throw new EOFException("stream ended after " + done
                            + " of " + length + " bytes");
                }
                destination[offset + done] = (byte) next;
                done++;
            } else {
                done += count;
            }
        }
    }
}
