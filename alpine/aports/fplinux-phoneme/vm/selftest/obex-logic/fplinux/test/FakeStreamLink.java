// SPDX-License-Identifier: GPL-2.0-only
package fplinux.test;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import javax.microedition.io.StreamConnection;
import org.fplinux.phoneme.bluetooth.BluetoothLink;

/** In-memory StreamConnection with an exact BluetoothLink state. */
public class FakeStreamLink implements StreamConnection, BluetoothLink {
    private final String address;
    private boolean open;
    private int linkState = BluetoothLink.LINK_PRESENT;

    public FakeStreamLink(String address) {
        this.address = address;
        this.open = true;
    }

    public InputStream openInputStream() throws IOException {
        if (!open) {
            throw new IOException("closed");
        }
        return new ByteArrayInputStream(new byte[0]);
    }

    public OutputStream openOutputStream() throws IOException {
        if (!open) {
            throw new IOException("closed");
        }
        return new ByteArrayOutputStream();
    }

    public DataInputStream openDataInputStream() throws IOException {
        return new DataInputStream(openInputStream());
    }

    public DataOutputStream openDataOutputStream() throws IOException {
        return new DataOutputStream(openOutputStream());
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
        return false;
    }

    public int linkState() throws IOException {
        if (!open) {
            throw new IOException("closed");
        }
        return linkState;
    }

    public void close() throws IOException {
        open = false;
    }
}
