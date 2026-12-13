// SPDX-License-Identifier: GPL-2.0-only
package javax.bluetooth;

import java.io.IOException;
import org.fplinux.phoneme.bluetooth.BluetoothConnections;
import org.fplinux.phoneme.bluetooth.BluetoothLink;
import fplinux.test.FakeBluetoothConnection;

/** Host checks for exact-endpoint authenticate/encrypt without upgrades. */
public final class RemoteDeviceExactTest {
    private static int checks;

    private RemoteDeviceExactTest() {
    }

    public static void main(String[] args) throws Exception {
        noOpenConnection();
        exactAuthenticate();
        exactEncrypt();
        absentAndUnavailable();
        registryChurn();
        registrySelectsMatchingOpenEndpoint();
        foreignAndClosed();
        System.out.println("REMOTE-DEVICE-EXACT-TESTS pass=" + checks
                + " fail=0");
    }

    private static void noOpenConnection() throws Exception {
        RemoteDevice device = new RemoteDevice("101010101010");
        try {
            device.authenticate();
            fail("authenticate accepted no open connection");
        } catch (IOException expected) {
            checks++;
        }
    }

    private static void exactAuthenticate() throws Exception {
        String address = "202020202020";
        RemoteDevice device = new RemoteDevice(address);
        FakeBluetoothConnection conn = new FakeBluetoothConnection(address,
                true, false);
        BluetoothConnections.register(conn);
        try {
            conn.setLinkState(BluetoothLink.LINK_PRESENT |
                    BluetoothLink.LINK_AUTH);
            require(device.authenticate(), "exact AUTH is true");
            conn.setLinkState(BluetoothLink.LINK_PRESENT);
            require(!device.authenticate(), "present without AUTH is false");
            conn.setLinkState(BluetoothLink.LINK_PRESENT |
                    BluetoothLink.LINK_ENCRYPT);
            require(!device.authenticate(), "ENC alone is not AUTH");
        } finally {
            conn.close();
            BluetoothConnections.unregister(conn);
        }
    }

    private static void exactEncrypt() throws Exception {
        String address = "303030303030";
        RemoteDevice device = new RemoteDevice(address);
        FakeBluetoothConnection conn = new FakeBluetoothConnection(address,
                true, false);
        BluetoothConnections.register(conn);
        try {
            conn.setLinkState(BluetoothLink.LINK_PRESENT |
                    BluetoothLink.LINK_AUTH | BluetoothLink.LINK_ENCRYPT);
            require(!device.encrypt(conn, true),
                    "AUTH|ENC without an acceptance handle is not enough");
            conn.setLinkState(BluetoothLink.LINK_PRESENT |
                    BluetoothLink.LINK_AUTH);
            require(!device.encrypt(conn, true),
                    "needs ENC change -> false");
            conn.setLinkState(BluetoothLink.LINK_PRESENT);
            require(!device.encrypt(conn, true),
                    "needs AUTH and ENC change -> false");
            require(device.encrypt(conn, false),
                    "present unencrypted encrypt(false) is true");

            conn.setLinkState(BluetoothLink.LINK_PRESENT |
                    BluetoothLink.LINK_ENCRYPT);
            require(!device.encrypt(conn, false),
                    "encrypted encrypt(false) is false");
        } finally {
            conn.close();
            BluetoothConnections.unregister(conn);
        }
    }

    private static void absentAndUnavailable() throws Exception {
        String address = "404040404040";
        RemoteDevice device = new RemoteDevice(address);
        FakeBluetoothConnection conn = new FakeBluetoothConnection(address,
                true, false);
        BluetoothConnections.register(conn);
        try {
            conn.setLinkState(BluetoothLink.LINK_ABSENT);
            require(!device.authenticate(), "absent is not authenticated");
            require(!device.encrypt(conn, true), "absent cannot encrypt");
            require(!device.encrypt(conn, false),
                    "absent encrypt(false) is not success");

            conn.setLinkState(BluetoothLink.LINK_UNAVAILABLE);
            require(!device.authenticate(), "unavailable is false");
            require(!device.encrypt(conn, false),
                    "unavailable encrypt(false) is false");
        } finally {
            conn.close();
            BluetoothConnections.unregister(conn);
        }
    }

    private static void registryChurn() throws Exception {
        String address = "505050505050";
        RemoteDevice device = new RemoteDevice(address);
        FakeBluetoothConnection[] churn = new FakeBluetoothConnection[32];
        for (int i = 0; i < churn.length; i++) {
            churn[i] = new FakeBluetoothConnection(address, true, false);
            churn[i].setLinkState(BluetoothLink.LINK_PRESENT |
                    BluetoothLink.LINK_AUTH);
            BluetoothConnections.register(churn[i]);
            churn[i].close();
        }
        FakeBluetoothConnection live = new FakeBluetoothConnection(address,
                true, false);
        live.setLinkState(BluetoothLink.LINK_PRESENT |
                BluetoothLink.LINK_AUTH);
        BluetoothConnections.register(live);
        try {
            require(device.authenticate(),
                    "live exact endpoint survives closed churn");
        } finally {
            live.close();
            BluetoothConnections.unregister(live);
            for (int i = 0; i < churn.length; i++) {
                BluetoothConnections.unregister(churn[i]);
            }
        }
    }

    private static void registrySelectsMatchingOpenEndpoint()
            throws Exception {
        String address = "606060606060";
        RemoteDevice device = new RemoteDevice(address);
        FakeBluetoothConnection foreign = new FakeBluetoothConnection(
                "616161616161", true, false);
        FakeBluetoothConnection stale = new FakeBluetoothConnection(address,
                false, false);
        FakeBluetoothConnection live = new FakeBluetoothConnection(address,
                true, false);
        BluetoothConnections.register(foreign);
        BluetoothConnections.register(stale);
        BluetoothConnections.register(live);
        try {
            foreign.setLinkState(BluetoothLink.LINK_PRESENT |
                    BluetoothLink.LINK_AUTH);
            stale.setLinkState(BluetoothLink.LINK_PRESENT |
                    BluetoothLink.LINK_AUTH);
            live.setLinkState(BluetoothLink.LINK_PRESENT |
                    BluetoothLink.LINK_AUTH);
            require(device.authenticate(), "matching live endpoint wins");
        } finally {
            foreign.close();
            stale.close();
            live.close();
            BluetoothConnections.unregister(foreign);
            BluetoothConnections.unregister(stale);
            BluetoothConnections.unregister(live);
        }
    }

    private static void foreignAndClosed() throws Exception {
        RemoteDevice device = new RemoteDevice("707070707070");
        FakeBluetoothConnection other = new FakeBluetoothConnection(
                "717171717171", true, false);
        FakeBluetoothConnection closed = new FakeBluetoothConnection(
                "707070707070", false, false);
        try {
            device.encrypt(other, true);
            fail("foreign accepted");
        } catch (IllegalArgumentException expected) {
            checks++;
        }
        try {
            device.encrypt(other, false);
            fail("foreign false accepted");
        } catch (IllegalArgumentException expected) {
            checks++;
        }
        try {
            device.encrypt(closed, true);
            fail("closed accepted");
        } catch (IOException expected) {
            checks++;
        }
    }

    private static void require(boolean condition, String message) {
        if (!condition) {
            fail(message);
        }
        checks++;
    }

    private static void fail(String message) {
        throw new IllegalStateException(message);
    }
}
