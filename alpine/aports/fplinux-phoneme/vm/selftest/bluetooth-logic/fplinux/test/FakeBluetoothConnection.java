// SPDX-License-Identifier: GPL-2.0-only
package fplinux.test;

import java.io.IOException;
import javax.microedition.io.Connection;
import org.fplinux.phoneme.bluetooth.BluetoothLink;

/** Open application connection without a live L2CAP security endpoint. */
public final class FakeBluetoothConnection implements Connection,
        BluetoothLink {
    private String address;
    private boolean open;
    private boolean serverSide;
    private int linkState = BluetoothLink.LINK_PRESENT;

    public FakeBluetoothConnection(String address, boolean open,
            boolean serverSide) {
        this.address = address;
        this.open = open;
        this.serverSide = serverSide;
    }

    public void setLinkState(int value) {
        linkState = value;
    }

    public String remoteAddress() throws IOException {
        return address;
    }

    public boolean isOpen() {
        return open;
    }

    public boolean serverSide() {
        return serverSide;
    }

    public int linkState() throws IOException {
        if (!open) {
            throw new IOException("connection closed");
        }
        return linkState;
    }

    public void close() throws IOException {
        open = false;
    }
}
