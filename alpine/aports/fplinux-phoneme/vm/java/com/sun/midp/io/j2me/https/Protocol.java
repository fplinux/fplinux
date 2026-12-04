// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.https;

import java.io.IOException;
import javax.microedition.io.HttpsConnection;
import javax.microedition.io.SecurityInfo;

public final class Protocol extends com.sun.midp.io.j2me.http.Protocol
        implements HttpsConnection {
    public Protocol() {
        super("https", 443);
    }

    public SecurityInfo getSecurityInfo() throws IOException {
        return getProtocolSecurityInfo();
    }
}
