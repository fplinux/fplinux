// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth.sdp.remote;

import java.io.IOException;
import org.fplinux.phoneme.bluetooth.Bluetooth;
import org.fplinux.phoneme.bluetooth.sdp.RemoteAttributes;
import javax.bluetooth.RemoteDevice;

/**
 * Specific-record backend over the product SDP KNI bridge.
 *
 * <p>One synchronous native slot is shared by populateRecord() and
 * selectService(), so callers serialize on {@link #LOCK}. The native result
 * stays alive only for the accessor reads and is freed before this method
 * returns; no native pointer or raw response buffer is retained.</p>
 */
public final class NativeSdpBackend implements ContextualBackend {
    public static final Object LOCK = new Object();
    static final int MAX_RETRIEVABLE_ATTRIBUTES = 59;

    private SdpValueMapper.LanguageContext context =
            SdpValueMapper.LanguageContext.EMPTY;
    private SdpValueMapper.LanguageContext pending;

    public void setContext(SdpValueMapper.LanguageContext value) {
        if (value == null) {
            throw new NullPointerException("language context");
        }
        context = value.copy();
        pending = null;
    }

    public SdpValueMapper.LanguageContext commitContext() {
        if (pending != null) {
            context = pending;
            pending = null;
        }
        return context.copy();
    }

    public SdpValueMapper.LanguageContext currentContext() {
        return context.copy();
    }

    public RemoteAttributes fetch(RemoteDevice host, long recordHandle,
            int[] attributeIDs) throws IOException {
        if (host == null || attributeIDs == null) {
            throw new NullPointerException("specific record");
        }
        synchronized (LOCK) {
            pending = null;
            int handle = Bluetooth.servicePopulate0(
                    host.getBluetoothAddress(), (int) recordHandle,
                    attributeIDs);
            if (handle == Bluetooth.SERVICE_BUSY) {
                throw new IOException("SDP busy");
            }
            if (handle == Bluetooth.SERVICE_NOT_FOUND) {
                return null;
            }
            if (handle <= 0) {
                throw new IOException("specific SDP record unavailable");
            }
            try {
                SdpValueMapper.Result result = result(handle);
                if (result.records.length == 0) {
                    return null;
                }
                try {
                    SdpValueMapper.LanguageContext fresh =
                            SdpValueMapper.languageContext(result, 0);
                    SdpValueMapper.LanguageContext effective =
                            fresh != null ? fresh : context;
                    RemoteAttributes values = SdpValueMapper.attributes(
                            result, 0, effective, attributeIDs);
                    pending = fresh;
                    return values;
                } catch (IllegalArgumentException malformed) {
                    throw new IOException("malformed SDP record");
                }
            } finally {
                Bluetooth.serviceResultFree0(handle);
            }
        }
    }

    /** Rebuilds the Java-side view of one live native result. */
    public static SdpValueMapper.Result result(int handle) {
        byte[] raw = Bluetooth.serviceResultRaw0(handle);
        if (raw == null) {
            raw = new byte[0];
        }
        int valueCount = Bluetooth.serviceValueCount0(handle);
        SdpValueMapper.Value[] values =
                new SdpValueMapper.Value[valueCount];
        for (int i = 0; i < valueCount; i++) {
            values[i] = new SdpValueMapper.Value(
                    Bluetooth.serviceValueType0(handle, i),
                    Bluetooth.serviceValueSize0(handle, i),
                    Bluetooth.serviceValueBoolean0(handle, i),
                    Bluetooth.serviceValueIntegerValid0(handle, i),
                    Bluetooth.serviceValueInteger0(handle, i),
                    Bluetooth.serviceValueOffset0(handle, i),
                    Bluetooth.serviceValueLength0(handle, i),
                    Bluetooth.serviceValueFirstChild0(handle, i),
                    Bluetooth.serviceValueChildCount0(handle, i),
                    Bluetooth.serviceValueNextSibling0(handle, i));
        }
        int attrCount = Bluetooth.serviceAttrCount0(handle);
        SdpValueMapper.Attribute[] attrs =
                new SdpValueMapper.Attribute[attrCount];
        for (int i = 0; i < attrCount; i++) {
            attrs[i] = new SdpValueMapper.Attribute(
                    Bluetooth.serviceAttrId0(handle, i),
                    Bluetooth.serviceAttrValueIndex0(handle, i));
        }
        int recordCount = Bluetooth.serviceRecordCount0(handle);
        SdpValueMapper.Record[] records =
                new SdpValueMapper.Record[recordCount];
        for (int i = 0; i < recordCount; i++) {
            records[i] = new SdpValueMapper.Record(
                    Bluetooth.serviceRecordHandle0(handle, i),
                    Bluetooth.serviceRecordHandlePresent0(handle, i),
                    0, 0,
                    Bluetooth.serviceRecordAttrStart0(handle, i),
                    Bluetooth.serviceRecordAttrCount0(handle, i),
                    Bluetooth.serviceRecordLanguage0(handle, i));
        }
        return new SdpValueMapper.Result(raw, values, attrs, records);
    }

    /** One remote search record using this backend and the product limit. */
    public static RemoteServiceRecord searchRecord(RemoteDevice host,
            SdpValueMapper.Result result, int index) {
        return SdpValueMapper.contextualSearchRecord(host, result, index,
                new NativeSdpBackend(), MAX_RETRIEVABLE_ATTRIBUTES);
    }
}
