// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.btspp;

import java.io.InputStream;
import javax.bluetooth.LocalAddressSeed;
import javax.bluetooth.RemoteDevice;
import org.fplinux.phoneme.bluetooth.BluetoothConnections;
import org.fplinux.phoneme.bluetooth.LinkSecurity;

/** Controlled reproduction: logical close does not close an owned stream fd. */
public final class RetainedStreamRegression {
    public static void main(String[] args) throws Exception {
        LocalAddressSeed.set("001122334455");
        NativeRfcomm.reset();
        HandoffNotifier notifier = new HandoffNotifier();
        Protocol connection = notifier.accept();
        int handle = NativeRfcomm.lastAccepted;
        InputStream stream = connection.openInputStream();
        RemoteDevice device = RemoteDevice.getRemoteDevice(connection);
        notifier.close();
        connection.close();
        if (NativeRfcomm.isClosed(handle) ||
                BluetoothConnections.findLinks("AABBCCDDEEFF").length != 0) {
            throw new IllegalStateException("invalid retained-stream setup");
        }
        LinkSecurity.reset();
        LinkSecurity.linkValue = LinkSecurity.ENCRYPTED;
        LinkSecurity.encryptedResult = 0;
        LinkSecurity.peerResult = 0;
        try {
            if (device.isEncrypted()) {
                throw new IllegalStateException(
                        "address-only transient ENC was reported as confirmed");
            }
            if (LinkSecurity.peerCalls != 1 || LinkSecurity.linkCalls != 0 ||
                    BluetoothConnections.findLinks("AABBCCDDEEFF").length != 0) {
                throw new IllegalStateException("native check or registration differs");
            }
        } finally {
            stream.close();
        }
        LinkSecurity.peerResult = -1;
        if (!device.isEncrypted() || LinkSecurity.linkCalls != 1) {
            throw new IllegalStateException("external ACL query was not preserved");
        }
        System.out.println("RETAINED-STREAM-PENDING pass");
    }
}
