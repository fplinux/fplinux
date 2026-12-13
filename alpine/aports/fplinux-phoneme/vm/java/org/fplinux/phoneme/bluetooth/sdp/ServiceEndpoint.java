// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth.sdp;

import java.util.Enumeration;
import javax.bluetooth.DataElement;
import javax.bluetooth.UUID;

/**
 * Typed endpoint extracted from the standard JSR-82 ProtocolDescriptorList
 * shapes:
 *
 * <pre>
 * btspp:   ((L2CAP), (RFCOMM, channel))
 * btl2cap: ((L2CAP, psm))
 * btgoep:  ((L2CAP), (RFCOMM, channel), (OBEX))
 * </pre>
 *
 * <p>The parser is deliberately strict about the mandatory part.  A list is
 * accepted only when the protocol order, the protocol UUIDs and the
 * protocol-specific parameter types match one of those shapes.  Any other
 * mandatory structure yields {@code null}; it is not guessed to be one of the
 * three transports.  In particular, the RFCOMM channel must be a U_INT_1 in
 * 1..30 and the L2CAP PSM must be a U_INT_2 in the legal dynamic range with
 * an odd least-significant byte and even higher bytes.</p>
 *
 * <p>JSR-82 PDF §10.6.2 allows a server to add further, well-formed protocol
 * descriptors above the fixed SPP stack.  Such descriptors keep the same
 * btspp URL and do not turn the record into btgoep.  OBEX is recognized as
 * btgoep when it directly follows RFCOMM and has no protocol-specific
 * parameters; further well-formed application protocol descriptors may
 * follow OBEX, but a second OBEX, a later/reordered OBEX or a malformed
 * descriptor is rejected.  A valid btl2cap lower layer may likewise carry
 * further application protocol descriptors above L2CAP; a second RFCOMM or
 * OBEX descriptor there is rejected.</p>
 */
public final class ServiceEndpoint {
    public static final int PROTOCOL_BTSPP = 1;
    public static final int PROTOCOL_BTL2CAP = 2;
    public static final int PROTOCOL_BTGOEP = 3;

    private static final UUID L2CAP_UUID = new UUID(0x0100L);
    private static final UUID RFCOMM_UUID = new UUID(0x0003L);
    private static final UUID OBEX_UUID = new UUID(0x0008L);

    private static final int RFCOMM_CHANNEL_MIN = 1;
    private static final int RFCOMM_CHANNEL_MAX = 30;
    private static final int PSM_MIN = 0x1001;
    private static final int PSM_MAX = 0xFFFF;

    private final int protocol;
    private final int rfcommChannel;
    private final int l2capPsm;

    ServiceEndpoint(int protocol, int rfcommChannel, int l2capPsm) {
        this.protocol = protocol;
        this.rfcommChannel = rfcommChannel;
        this.l2capPsm = l2capPsm;
    }

    /**
     * Extracts a standard endpoint, or returns {@code null} when the value is
     * not the ProtocolDescriptorList shape of btspp, btl2cap or btgoep.
     */
    public static ServiceEndpoint fromProtocolDescriptorList(DataElement value) {
        if (isType(value, DataElement.DATALT)) {
            return fromAlternatives(value);
        }
        if (!isType(value, DataElement.DATSEQ)) {
            return null;
        }
        DataElement[] protocols = elements(value);
        if (protocols == null || protocols.length < 1) {
            return null;
        }
        for (int i = 0; i < protocols.length; i++) {
            if (!isType(protocols[i], DataElement.DATSEQ)) {
                return null;
            }
        }

        DataElement[] first = elements(protocols[0]);
        if (first == null || first.length < 1 || first.length > 2) {
            return null;
        }
        if (!hasUuid(first[0], L2CAP_UUID)) {
            return null;
        }

        if (first.length == 2) {
            long psm = unsignedValue(first[1], DataElement.U_INT_2);
            if (!isLegalPsm(psm)) {
                return null;
            }
            for (int i = 1; i < protocols.length; i++) {
                DataElement[] upper = elements(protocols[i]);
                if (!isWellFormedExtra(upper)) {
                    return null;
                }
                UUID uuid = uuidOf(upper);
                if (L2CAP_UUID.equals(uuid) || RFCOMM_UUID.equals(uuid)
                        || OBEX_UUID.equals(uuid)) {
                    return null;
                }
            }
            return new ServiceEndpoint(PROTOCOL_BTL2CAP, -1, (int) psm);
        }

        if (protocols.length < 2) {
            return null;
        }
        DataElement[] second = elements(protocols[1]);
        if (second == null || second.length != 2) {
            return null;
        }
        if (!hasUuid(second[0], RFCOMM_UUID)) {
            return null;
        }
        long channel = unsignedValue(second[1], DataElement.U_INT_1);
        if (channel < RFCOMM_CHANNEL_MIN || channel > RFCOMM_CHANNEL_MAX) {
            return null;
        }

        boolean obex = false;
        for (int i = 2; i < protocols.length; i++) {
            DataElement[] extra = elements(protocols[i]);
            if (!isWellFormedExtra(extra)) {
                return null;
            }
            UUID uuid = uuidOf(extra);
            if (OBEX_UUID.equals(uuid)) {
                if (i != 2 || extra.length != 1) {
                    return null;
                }
                obex = true;
            } else if (L2CAP_UUID.equals(uuid) || RFCOMM_UUID.equals(uuid)) {
                return null;
            }
        }
        return new ServiceEndpoint(obex ? PROTOCOL_BTGOEP : PROTOCOL_BTSPP,
                (int) channel, -1);
    }

    /**
     * A normal ProtocolDescriptorList may be a DATALT whose alternatives are
     * candidate protocol stacks.  Select the first alternative that is a
     * complete standard btspp/btl2cap/btgoep stack; malformed or unknown
     * alternatives are skipped.  The caller's security and master arguments
     * are not changed by this selection.
     */
    private static ServiceEndpoint fromAlternatives(DataElement value) {
        int size = value.getSize();
        Enumeration alternatives = (Enumeration) value.getValue();
        int seen = 0;
        while (alternatives.hasMoreElements()) {
            Object element = alternatives.nextElement();
            if (!(element instanceof DataElement)) {
                return null;
            }
            DataElement alternative = (DataElement) element;
            if (isType(alternative, DataElement.DATSEQ)) {
                ServiceEndpoint endpoint =
                        fromProtocolDescriptorList(alternative);
                if (endpoint != null) {
                    return endpoint;
                }
            }
            seen++;
            if (seen > size) {
                return null;
            }
        }
        return null;
    }

    public int getProtocol() {
        return protocol;
    }

    public String getScheme() {
        switch (protocol) {
        case PROTOCOL_BTSPP:
            return "btspp";
        case PROTOCOL_BTL2CAP:
            return "btl2cap";
        case PROTOCOL_BTGOEP:
            return "btgoep";
        default:
            throw new IllegalStateException("endpoint protocol");
        }
    }

    /** RFCOMM channel for btspp/btgoep, otherwise -1. */
    public int getRfcommChannel() {
        return rfcommChannel;
    }

    /** L2CAP PSM for btl2cap, otherwise -1. */
    public int getL2capPsm() {
        return l2capPsm;
    }

    public boolean isObex() {
        return protocol == PROTOCOL_BTGOEP;
    }

    private static boolean isType(DataElement value, int type) {
        return value != null && value.getDataType() == type;
    }

    private static DataElement[] elements(DataElement sequence) {
        if (!isType(sequence, DataElement.DATSEQ)) {
            return null;
        }
        int size = sequence.getSize();
        DataElement[] result = new DataElement[size];
        Enumeration values = (Enumeration) sequence.getValue();
        for (int i = 0; i < size; i++) {
            if (!values.hasMoreElements()) {
                return null;
            }
            Object element = values.nextElement();
            if (!(element instanceof DataElement)) {
                return null;
            }
            result[i] = (DataElement) element;
        }
        if (values.hasMoreElements()) {
            return null;
        }
        return result;
    }

    private static boolean hasUuid(DataElement value, UUID expected) {
        if (!isType(value, DataElement.UUID)) {
            return false;
        }
        Object actual = value.getValue();
        return actual instanceof UUID && expected.equals(actual);
    }

    /**
     * An extra protocol descriptor above the fixed lower stack: a non-empty
     * DATSEQ whose first element is a UUID and whose remaining elements are
     * non-null protocol-specific parameters.  Its UUID is not interpreted as
     * a transport by itself.
     */
    private static boolean isWellFormedExtra(DataElement[] extra) {
        if (extra == null || extra.length < 1) {
            return false;
        }
        if (!isType(extra[0], DataElement.UUID)) {
            return false;
        }
        for (int i = 1; i < extra.length; i++) {
            if (extra[i] == null) {
                return false;
            }
        }
        return true;
    }

    private static UUID uuidOf(DataElement[] sequence) {
        Object value = sequence[0].getValue();
        return value instanceof UUID ? (UUID) value : null;
    }

    /** Returns the value for an exact unsigned type, or -1. */
    private static long unsignedValue(DataElement value, int type) {
        if (!isType(value, type)) {
            return -1;
        }
        return value.getLong();
    }

    private static boolean isLegalPsm(long psm) {
        if (psm < PSM_MIN || psm > PSM_MAX) {
            return false;
        }
        return (psm & 0xFFL) % 2 == 1 && ((psm >>> 8) & 0xFFL) % 2 == 0;
    }
}
