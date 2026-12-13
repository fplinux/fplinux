// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.bluetooth;

import java.io.IOException;
import javax.bluetooth.RemoteDevice;
import javax.microedition.midlet.MIDlet;

/**
 * A cold remote-name lookup must yield to another Java thread while the
 * delayed initial BlueZ inventory is still pending.
 */
public final class BluetoothColdNameMIDlet extends MIDlet {
    private static final class Peer extends RemoteDevice {
        Peer() {
            super("AABBCCDDEEFF");
        }
    }

    protected void startApp() {
        try {
            Preemption.Flag flag = Preemption.start();
            String name = new Peer().getFriendlyName(false);
            Preemption.requireRanBeforeReturn(flag);
            if (!"Nearby phone".equals(name)) {
                throw new IllegalStateException("cold name " + name);
            }
            System.out.println(
                    "PM-BLUETOOTH cold name=Nearby phone preempted=yes");
        } catch (IOException failure) {
            failure.printStackTrace();
        } catch (RuntimeException failure) {
            failure.printStackTrace();
        } finally {
            notifyDestroyed();
        }
    }

    protected void pauseApp() {
    }

    protected void destroyApp(boolean unconditional) {
    }
}
