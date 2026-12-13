// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth.sdp;

import javax.bluetooth.DataElement;

/**
 * Attribute values returned by {@link SpecificRecordBackend}.
 *
 * <p>The arrays are copied on construction.  Attribute IDs are 16-bit
 * unsigned values; a null value means that the backend could not obtain that
 * attribute.  The returned order is not significant.  Duplicate attribute
 * IDs are rejected because the record merge must be unambiguous.</p>
 */
public final class RemoteAttributes {
    private static final int MAX_ATTRIBUTE_ID = 0xFFFF;

    private final int[] attributeIDs;
    private final DataElement[] values;

    public RemoteAttributes(int[] attributeIDs, DataElement[] values) {
        if (attributeIDs == null) {
            throw new NullPointerException("attribute IDs");
        }
        if (values == null) {
            throw new NullPointerException("attribute values");
        }
        if (attributeIDs.length != values.length) {
            throw new IllegalArgumentException("attribute ID/value count");
        }
        this.attributeIDs = new int[attributeIDs.length];
        this.values = new DataElement[values.length];
        System.arraycopy(attributeIDs, 0, this.attributeIDs, 0,
                attributeIDs.length);
        System.arraycopy(values, 0, this.values, 0, values.length);
        for (int i = 0; i < this.attributeIDs.length; i++) {
            int id = this.attributeIDs[i];
            if (id < 0 || id > MAX_ATTRIBUTE_ID) {
                throw new IllegalArgumentException("attribute ID");
            }
        }
        if (IntArray.hasDuplicate(IntArray.sortedCopy(this.attributeIDs))) {
            throw new IllegalArgumentException("duplicate attribute ID");
        }
    }

    public int size() {
        return attributeIDs.length;
    }

    public int getAttributeID(int index) {
        return attributeIDs[index];
    }

    public DataElement getValue(int index) {
        return values[index];
    }
}
