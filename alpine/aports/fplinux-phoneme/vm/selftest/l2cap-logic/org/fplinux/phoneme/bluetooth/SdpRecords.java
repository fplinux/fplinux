// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth;

import java.io.IOException;

/**
 * Host-test replacement for the typed SDP KNI bridge.
 *
 * <p>The real {@code registerRecord/updateRecord/remove} methods need the
 * private system D-Bus registry.  This fake records exact calls and can fail
 * them on demand so the notifier's ownership and error handling are checked
 * without a radio or BlueZ.</p>
 */
public final class SdpRecords {
    public static int registerResult = 0x00010001;
    public static IOException registerError;
    public static IOException updateError;
    public static IOException removeError;

    public static int registerCalls;
    public static int updateCalls;
    public static int removeCalls;
    public static String lastOwner;
    public static int lastHandle;
    public static byte[] lastRecord;
    public static int lastServiceClasses;

    private SdpRecords() {
    }

    public static synchronized void reset() {
        registerResult = 0x00010001;
        registerError = null;
        updateError = null;
        removeError = null;
        registerCalls = 0;
        updateCalls = 0;
        removeCalls = 0;
        lastOwner = null;
        lastHandle = 0;
        lastRecord = null;
        lastServiceClasses = 0;
    }

    public static synchronized int registerRecord(String ownerPath,
            byte[] record) throws IOException {
        registerCalls++;
        lastOwner = ownerPath;
        lastRecord = record;
        if (registerError != null) {
            throw registerError;
        }
        return registerResult;
    }

    public static synchronized int registerRecordWithClasses(String ownerPath,
            byte[] record, int serviceClasses) throws IOException {
        lastServiceClasses = serviceClasses;
        return registerRecord(ownerPath, record);
    }

    public static synchronized void updateRecord(String ownerPath, int handle,
            byte[] record) throws IOException {
        updateCalls++;
        lastOwner = ownerPath;
        lastHandle = handle;
        lastRecord = record;
        if (updateError != null) {
            throw updateError;
        }
    }

    public static synchronized void updateRecordWithClasses(String ownerPath,
            int handle, byte[] record, int serviceClasses) throws IOException {
        lastServiceClasses = serviceClasses;
        updateRecord(ownerPath, handle, record);
    }

    public static synchronized void remove(String ownerPath, int handle)
            throws IOException {
        removeCalls++;
        lastOwner = ownerPath;
        lastHandle = handle;
        if (removeError != null) {
            throw removeError;
        }
    }
}
