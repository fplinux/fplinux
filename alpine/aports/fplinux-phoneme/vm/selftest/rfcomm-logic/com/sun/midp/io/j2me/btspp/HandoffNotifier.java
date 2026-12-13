// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.btspp;

import java.io.IOException;

/**
 * Test fixture using the production notifier without publishing an SDP record.
 */
final class HandoffNotifier {
    private final BtsppNotifier notifier;

    HandoffNotifier() throws IOException {
        notifier = new BtsppNotifier(RfcommUrl.parse("//localhost:ABCD"),
                false);
    }

    int channel() {
        return notifier.channel();
    }

    Protocol accept() throws IOException {
        return (Protocol) notifier.acceptRaw();
    }

    void close() throws IOException {
        notifier.close();
    }
}
