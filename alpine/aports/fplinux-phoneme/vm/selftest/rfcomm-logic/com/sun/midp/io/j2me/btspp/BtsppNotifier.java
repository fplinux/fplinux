// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.btspp;

import java.io.IOException;
import javax.microedition.io.StreamConnection;
import javax.microedition.io.StreamConnectionNotifier;

/** Host compile stub: the test uses HandoffNotifier instead. */
final class BtsppNotifier implements StreamConnectionNotifier {
    BtsppNotifier(RfcommUrl url) throws IOException {
    }

    public StreamConnection acceptAndOpen() throws IOException {
        throw new IOException("notifier stub");
    }

    public void close() throws IOException {
    }
}
