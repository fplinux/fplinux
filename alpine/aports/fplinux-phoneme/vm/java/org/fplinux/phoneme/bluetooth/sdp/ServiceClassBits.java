// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth.sdp;

/**
 * Validation of the major service class bits accepted by
 * {@code ServiceRecord.setDeviceServiceClasses(int)}.
 *
 * <p>The Class of Device record carries the service class field in bits
 * 13..23.  Of those, bit 13 is Limited Discoverable Mode and bits 14 and 15
 * are reserved.  The remaining bits 16..23 are the major service classes
 * that a server may request for a record:</p>
 *
 * <pre>
 * 0x00010000 Positioning
 * 0x00020000 Networking
 * 0x00040000 Rendering
 * 0x00080000 Capturing
 * 0x00100000 Object Transfer
 * 0x00200000 Audio
 * 0x00400000 Telephony
 * 0x00800000 Information
 * </pre>
 *
 * <p>Zero is not an OR of one or more major service classes, and bit 13 is
 * expressly rejected by the ServiceRecord documentation.  Reserved bits and
 * the format, major-device and minor-device fields are also rejected.</p>
 */
final class ServiceClassBits {
    static final int MAJOR_SERVICE_MASK = 0x00FF0000;

    private ServiceClassBits() {
    }

    static boolean isValid(int classes) {
        return classes != 0 && (classes & ~MAJOR_SERVICE_MASK) == 0;
    }
}
