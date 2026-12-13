// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth;

import javax.bluetooth.BluetoothStateException;

/**
 * Native BlueZ adapter and inquiry bridge for javax.bluetooth. Only the
 * public API classes use this package.
 */
public final class Bluetooth {
    public static final int EVENT_DEVICE = 1;
    public static final int EVENT_COMPLETED = 2;
    public static final int EVENT_SERVICE_RECORDS = 3;
    public static final int EVENT_SERVICE_COMPLETED = 4;

    /* Must match the status values in fplinux-pm-sdp-client.c. */
    public static final int SERVICE_OK = 0;
    public static final int SERVICE_BUSY = -1;
    public static final int SERVICE_RADIO = -2;
    public static final int SERVICE_INVALID = -3;
    public static final int SERVICE_NOMEM = -4;
    public static final int SERVICE_IO = -5;
    public static final int SERVICE_NOT_FOUND = -6;

    private Bluetooth() {
    }

    /** One queued inquiry or service event; the native side fills these fields. */
    public static final class Event {
        public int type;
        public String address;
        public int deviceClass;
        public int result;
        public int transID;
        public int recordCount;
        public int resultHandle;
    }

    /** Connects to BlueZ and waits until one adapter is known. */
    public static native boolean ensure0();

    public static native boolean isPowerOn0();

    /** 12 uppercase hexadecimal digits, or null without an adapter. */
    public static native String address0();

    /** True only when the adapter inventory is loaded and confirms no adapter. */
    public static native boolean addressAbsent0();

    /** BlueZ Alias, or null when no name is known. */
    public static native String name0();

    /** Adapter Class masked to 24 bits, or -1 when BlueZ reports none. */
    public static native int class0();

    /**
     * Resolves a remote Device1.Name through the private owner-safe resolver.
     * false may use a cached or live known name; true always asks. Returns
     * null when the kernel or daemon has no resolver, and throws IOException
     * for an unavailable adapter or a failed request.
     */
    public static native String remoteName0(String address, boolean alwaysAsk);

    /**
     * A successful cached remote name for this address, including the empty
     * string, or null without a cached result. This pure lookup never waits
     * for a live name request.
     */
    public static native String cachedName0(String address);

    /**
     * BlueZ Device1.Trusted: 1 when set, 0 when the device is known and not
     * trusted, -1 when BlueZ or the device is unavailable. Pairing and a live
     * ACL are not read here.
     */
    public static native int trusted0(String address);

    /**
     * Live ACL flags: bit 0 authenticated, bit 1 encrypted. Zero means no ACL
     * or neither bit; -1 means the state cannot be read. Requested transport
     * security and L2CAP/RFCOMM legacy flags are not used.
     */
    public static native int linkState0(String address);

    public static native int discoverable0();

    /**
     * Changes the local discoverable mode. mode is 0 (off), 1 (general) or
     * 2 (limited); timeout is in seconds and must be non-zero for limited.
     * Returns false when BlueZ or the controller refuses the request.
     */
    public static native boolean setDiscoverable0(int mode, int timeout)
            throws BluetoothStateException;

    /** CACHED addresses in BlueZ's store; PREKNOWN is always empty. */
    public static native String[] retrieve0(int option);

    public static native boolean startInquiry0()
            throws BluetoothStateException;

    public static native boolean cancelInquiry0();

    /** Release an inquiry whose Java consumer failed to start or run. */
    public static native boolean abandonInquiry0();

    /** Starts one asynchronous combined SDP search; transID is already public. */
    public static native int serviceSearch0(String address, byte[][] uuids,
                                            int[] attrs, int transID);

    /** Cancels only the active asynchronous search with this transaction ID. */
    public static native boolean serviceCancel0(int transID);

    /** Starts one synchronous specific-record request; returns a result handle. */
    public static native int servicePopulate0(String address, int handle,
                                              int[] attrs);

    /**
     * Starts one synchronous selectService search; returns a result handle
     * with the whole records currently available.
     */
    public static native int serviceSelectSync0(String address, byte[][] uuids,
                                                int[] attrs);

    /** Sends the retained continuation; SERVICE_NOT_FOUND means complete. */
    public static native int serviceSelectContinue0(int result);

    public static native byte[] serviceResultRaw0(int result);
    public static native int serviceRecordCount0(int result);
    public static native int serviceRecordHandle0(int result, int record);
    public static native boolean serviceRecordHandlePresent0(int result,
                                                             int record);
    public static native int serviceRecordAttrStart0(int result, int record);
    public static native int serviceRecordAttrCount0(int result, int record);
    /** Compact MIBenum/base pairs for one record, or null without 0x0006. */
    public static native byte[] serviceRecordLanguage0(int result, int record);
    public static native int serviceAttrCount0(int result);
    public static native int serviceAttrId0(int result, int attr);
    public static native int serviceAttrValueIndex0(int result, int attr);
    public static native int serviceValueCount0(int result);
    public static native int serviceValueType0(int result, int value);
    public static native int serviceValueSize0(int result, int value);
    public static native boolean serviceValueBoolean0(int result, int value);
    public static native boolean serviceValueIntegerValid0(int result,
                                                           int value);
    public static native long serviceValueInteger0(int result, int value);
    public static native int serviceValueOffset0(int result, int value);
    public static native int serviceValueLength0(int result, int value);
    public static native int serviceValueFirstChild0(int result, int value);
    public static native int serviceValueChildCount0(int result, int value);
    public static native int serviceValueNextSibling0(int result, int value);
    public static native boolean serviceResultFree0(int result);

    public static native void initEvent0(Event event);

    /** Blocks only the calling Java thread until an event is queued. */
    public static native boolean nextEvent0(Event event);
}
