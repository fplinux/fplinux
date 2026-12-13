package org.fplinux.phoneme.obex;

import javax.obex.*;

import java.io.IOException;
import java.util.Vector;

/**
 * Packet/header ordering and complete-header splitting for client requests.
 */
final class ObexClientPackets {

    private ObexClientPackets() {
    }

    static Vector encode(HeaderSetImpl headers) throws IOException {
        if (headers == null) {
            return new Vector();
        }
        return headers.toObexHeaders(null);
    }

    static boolean containsHeader(Vector headers, int id) {
        for (int i = 0; i < headers.size(); i++) {
            if (((ObexHeader) headers.elementAt(i)).getId() == id) {
                return true;
            }
        }
        return false;
    }

    static int encodedLength(Vector headers) throws IOException {
        int total = 0;
        for (int i = 0; i < headers.size(); i++) {
            int length = ((ObexHeader) headers.elementAt(i)).encodedLength();
            if (length > 0xFFFF - total) {
                return 0x10000;
            }
            total += length;
        }
        return total;
    }

    /**
     * Splits complete headers into as many packets as needed. Target is first
     * and header bytes are never split. A managed Connection ID is reserved in
     * every packet except the packet carrying Target, so a later packet of the
     * same request still fits its Connection ID.
     */
    static Vector split(Vector headers, int maxPacket, long connectionId,
            boolean includeConnectionId) throws IOException {
        Vector ordered = targetFirst(headers);
        Vector packets = new Vector();
        int index = 0;
        do {
            Vector packet = new Vector();
            boolean target = false;
            int used = 0;
            while (index < ordered.size()) {
                ObexHeader header = (ObexHeader) ordered.elementAt(index);
                boolean carriesTarget = target
                        || header.getId() == HeaderSet.TARGET;
                int fixed = 3 + (includeConnectionId && !carriesTarget ? 5 : 0);
                int length = header.encode().length;
                if (used + length > maxPacket - fixed) {
                    if (packet.size() == 0) {
                        throw new ObexLocalException("OBEX header does not "
                                + "fit in one packet");
                    }
                    break;
                }
                packet.addElement(header);
                used += length;
                if (carriesTarget) {
                    target = true;
                }
                index++;
            }
            packets.addElement(packet);
        } while (index < ordered.size());
        return packets;
    }

    /**
     * Adds the managed Connection ID unless this packet carries Target. The
     * decision is per packet, so a later call with the same established ID but
     * no Target keeps the Connection ID.
     */
    static void add(ObexPacket packet, Vector headers, long connectionId,
            boolean includeConnectionId) {
        if (includeConnectionId
                && !containsHeader(headers, HeaderSet.TARGET)) {
            packet.addRawHeader(ObexHeader.CONNECTION_ID, u32(connectionId));
        }
        Vector ordered = targetFirst(headers);
        for (int i = 0; i < ordered.size(); i++) {
            packet.addHeader((ObexHeader) ordered.elementAt(i));
        }
    }

    private static Vector targetFirst(Vector headers) {
        Vector out = new Vector();
        int targetIndex = -1;
        for (int i = 0; i < headers.size(); i++) {
            if (((ObexHeader) headers.elementAt(i)).getId()
                    == HeaderSet.TARGET) {
                targetIndex = i;
                break;
            }
        }
        if (targetIndex >= 0) {
            out.addElement(headers.elementAt(targetIndex));
        }
        for (int i = 0; i < headers.size(); i++) {
            if (i != targetIndex) {
                out.addElement(headers.elementAt(i));
            }
        }
        return out;
    }

    private static byte[] u32(long value) {
        return new byte[] {
            (byte) (value >>> 24),
            (byte) (value >>> 16),
            (byte) (value >>> 8),
            (byte) value
        };
    }
}
