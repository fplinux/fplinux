// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.bluetooth;

import java.io.IOException;
import javax.bluetooth.BluetoothConnectionException;
import javax.microedition.io.Connector;
import javax.microedition.midlet.MIDlet;

/**
 * A cold numeric btspp open against an adapter whose delayed inventory says
 * powered off must wait for that readiness, run another Java thread before
 * returning, and report the radio-off connection status instead of a parse
 * or generic socket failure.
 */
public final class BluetoothColdRfcommMIDlet extends MIDlet {
    protected void startApp() {
        try {
            Preemption.Flag flag = Preemption.start();
            long started = System.currentTimeMillis();
            try {
                Connector.open("btspp://AABBCCDDEEFF:1",
                        Connector.READ_WRITE, true).close();
                throw new IllegalStateException("cold btspp opened");
            } catch (BluetoothConnectionException expected) {
                if (expected.getStatus() !=
                        BluetoothConnectionException.FAILED_NOINFO) {
                    throw new IllegalStateException("status " +
                            expected.getStatus());
                }
            } catch (IOException unexpected) {
                throw new IllegalStateException(unexpected.toString());
            }
            long elapsed = System.currentTimeMillis() - started;
            Preemption.requireRanBeforeReturn(flag);
            if (elapsed < 250) {
                throw new IllegalStateException(
                        "did not wait for delayed adapter, elapsed=" + elapsed);
            }
            System.out.println(
                    "PM-BLUETOOTH cold rfcomm=FAILED_NOINFO"
                    + " delayed=yes preempted=yes");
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
