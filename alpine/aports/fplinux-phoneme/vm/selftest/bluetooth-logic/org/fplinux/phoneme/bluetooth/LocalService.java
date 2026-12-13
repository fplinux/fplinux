// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth;

import javax.bluetooth.ServiceRecord;
import javax.bluetooth.ServiceRegistrationException;

/** A local Bluetooth service whose record can be published or updated. */
public interface LocalService {
    ServiceRecord getServiceRecord();

    void updateServiceRecord(ServiceRecord record)
            throws ServiceRegistrationException;

    boolean isServiceClosed();
}
