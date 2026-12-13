// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth;

import java.io.IOException;

/**
 * KNI bridge to the private org.fplinux.SdpRecords1 BlueZ interface.
 *
 * <p>The native side owns one private system-bus connection. Its unique sender
 * plus the Java-provided owner object path own each record. Register returns
 * the real SDP handle; Update and Remove must use the same owner and handle.
 * Closing the VM connection removes every record still owned by it.</p>
 */
public final class SdpRecords {
    private SdpRecords() {
    }

    public static native void remove(String ownerPath, int handle) throws IOException;

    /**
     * Registers one complete encoded SDP attribute list and returns its real
     * handle. The record must not contain a record handle. The service class
     * argument is the record's major-service-class contribution; the native
     * bridge uses zero only when the public API supplied no contribution.
     */
    public static int registerRecord(String ownerPath, byte[] record)
            throws IOException {
        return registerRecordWithClasses(ownerPath, record, 0);
    }

    public static native int registerRecordWithClasses(String ownerPath,
            byte[] record, int serviceClasses) throws IOException;

    /**
     * Replaces the attribute list of the record owned by ownerPath and handle.
     * The endpoint type and channel/PSM must remain unchanged. The service
     * class argument replaces this record's previous contribution.
     */
    public static void updateRecord(String ownerPath, int handle,
            byte[] record) throws IOException {
        updateRecordWithClasses(ownerPath, handle, record, 0);
    }

    public static native void updateRecordWithClasses(String ownerPath,
            int handle, byte[] record, int serviceClasses) throws IOException;
}
