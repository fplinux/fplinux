// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth.sdp.remote;

import java.io.IOException;
import javax.bluetooth.DataElement;
import javax.bluetooth.RemoteDevice;
import javax.bluetooth.ServiceRecord;
import org.fplinux.phoneme.bluetooth.sdp.ServiceRecordImpl;

/**
 * Small remote ServiceRecord wrapper. The backend owns the language context;
 * a successful populate commits the response context, while a failed or
 * empty populate leaves it untouched.
 */
public final class RemoteServiceRecord implements ServiceRecord {
    private final ServiceRecordImpl delegate;
    private final ContextualBackend backend;

    RemoteServiceRecord(ServiceRecordImpl delegate, ContextualBackend backend) {
        if (delegate == null || backend == null) {
            throw new NullPointerException("remote record");
        }
        this.delegate = delegate;
        this.backend = backend;
    }

    public DataElement getAttributeValue(int attrID) {
        return delegate.getAttributeValue(attrID);
    }

    public RemoteDevice getHostDevice() {
        return delegate.getHostDevice();
    }

    public int[] getAttributeIDs() {
        return delegate.getAttributeIDs();
    }

    public synchronized boolean populateRecord(int[] attrIDs)
            throws IOException {
        boolean updated = delegate.populateRecord(attrIDs);
        if (updated) {
            backend.commitContext();
        }
        return updated;
    }

    public String getConnectionURL(int requiredSecurity, boolean mustBeMaster) {
        return delegate.getConnectionURL(requiredSecurity, mustBeMaster);
    }

    public void setDeviceServiceClasses(int classes) {
        delegate.setDeviceServiceClasses(classes);
    }

    public boolean setAttributeValue(int attrID, DataElement attrValue) {
        return delegate.setAttributeValue(attrID, attrValue);
    }

    /** A copy for diagnostics/tests; the caller cannot mutate the record. */
    public SdpValueMapper.LanguageContext languageContext() {
        return backend.currentContext();
    }
}
