// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth.sdp;

import java.util.Enumeration;
import javax.bluetooth.DataElement;

/**
 * Deep copy of a DataElement tree.
 *
 * <p>This is used only at the internal remote-record boundary: a backend
 * response is transferred into the record so that the backend may reuse its
 * own values.  It is not used by the public getAttributeValue and
 * setAttributeValue methods; JSR-82 does not require defensive copies there
 * and the reference implementation stores the supplied DataElement.</p>
 */
final class DataElementCopy {
    private DataElementCopy() {
    }

    static DataElement copy(DataElement source) {
        if (source == null) {
            return null;
        }
        switch (source.getDataType()) {
        case DataElement.NULL:
            return new DataElement(DataElement.NULL);
        case DataElement.BOOL:
            return new DataElement(source.getBoolean());
        case DataElement.U_INT_1:
        case DataElement.U_INT_2:
        case DataElement.U_INT_4:
        case DataElement.INT_1:
        case DataElement.INT_2:
        case DataElement.INT_4:
        case DataElement.INT_8:
            return new DataElement(source.getDataType(), source.getLong());
        case DataElement.U_INT_8:
        case DataElement.U_INT_16:
        case DataElement.INT_16:
        case DataElement.UUID:
        case DataElement.STRING:
        case DataElement.URL:
            return new DataElement(source.getDataType(), source.getValue());
        case DataElement.DATSEQ:
        case DataElement.DATALT:
            DataElement sequence = new DataElement(source.getDataType());
            Enumeration elements = (Enumeration) source.getValue();
            while (elements.hasMoreElements()) {
                sequence.addElement(copy((DataElement) elements.nextElement()));
            }
            return sequence;
        default:
            throw new IllegalArgumentException("unknown data element type");
        }
    }
}
