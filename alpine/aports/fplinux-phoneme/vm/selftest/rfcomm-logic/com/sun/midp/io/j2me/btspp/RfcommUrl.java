// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.btspp;

import java.io.IOException;

/** Host compile stub: the test never opens a URL. */
final class RfcommUrl {
    final boolean server;
    final String peer;
    final int channel;
    final int security = 0;

    private RfcommUrl(boolean server, String peer, int channel) {
        this.server = server;
        this.peer = peer;
        this.channel = channel;
    }

    static RfcommUrl parse(String text) throws IOException {
        throw new IOException("URL parsing is not part of this test");
    }
}
