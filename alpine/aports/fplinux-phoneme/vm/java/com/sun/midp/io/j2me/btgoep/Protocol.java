// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.btgoep;

import java.io.IOException;
import javax.microedition.io.Connection;
import javax.microedition.io.Connector;
import com.sun.cldc.io.ConnectionBaseInterface;
import com.sun.midp.io.j2me.btspp.BtgoepTransport;
import com.sun.midp.security.Permissions;
import com.sun.midp.security.SecurityToken;

/**
 * OBEX over Bluetooth GCF protocol.
 *
 * <p>The btspp transport owns URL validation, RFCOMM security, the numeric
 * connection and the listener. This class only exposes the {@code btgoep}
 * scheme to {@link Connector} and returns the public OBEX connection types.</p>
 */
public final class Protocol implements ConnectionBaseInterface {
    public Protocol() {
    }

    public Connection openPrim(String name, int mode, boolean timeouts)
            throws IOException {
        BtgoepTransport.checkPermission(name);
        return BtgoepTransport.open(name, mode, timeouts);
    }

    public Connection openPrim(SecurityToken token, String name)
            throws IOException {
        token.checkIfPermissionAllowed(Permissions.MIDP);
        token.checkIfPermissionAllowed(BtgoepTransport.permissionName(name));
        return BtgoepTransport.open(name, Connector.READ_WRITE, true);
    }
}
