// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth;

/**
 * A ServiceRecord owned by a local service. LocalDevice.updateRecord uses
 * this narrow identity instead of comparing public record contents alone.
 */
public interface LocalServiceRecord {
    LocalService serviceOwner();
}
