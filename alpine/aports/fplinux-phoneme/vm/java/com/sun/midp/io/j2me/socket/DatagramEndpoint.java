// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.socket;

import java.io.IOException;
import javax.microedition.io.Connection;
import javax.microedition.io.Connector;
import javax.microedition.io.Datagram;
import javax.microedition.io.UDPDatagramConnection;
import com.sun.cldc.io.ConnectionBaseInterface;
import com.sun.midp.io.HttpUrl;
import com.sun.midp.io.j2me.datagram.DatagramObject;

public class DatagramEndpoint implements UDPDatagramConnection, ConnectionBaseInterface {
    private static final int MAXIMUM_LENGTH = 65507;
    private int handle;
    private int mode;
    private String destination;

    protected DatagramEndpoint() {}

    public final Connection openPrim(String name, int mode, boolean timeouts)
            throws IOException {
        if (mode != Connector.READ && mode != Connector.WRITE && mode != Connector.READ_WRITE) {
            throw new IllegalArgumentException("Invalid datagram mode");
        }
        HttpUrl url = NativeNetwork.parse("datagram", name);
        String address = "datagram:" + name;
        handle = NativeNetwork.bind(url.host == null ? Math.max(0, url.port) : 0, true);
        this.mode = mode;
        if (url.host != null) {
            destination = address;
        }
        return this;
    }

    private void ensureOpen() throws IOException {
        if (handle == 0) {
            throw new IOException("Datagram connection closed");
        }
    }

    public final String getLocalAddress() throws IOException {
        ensureOpen();
        return NativeNetwork.address(handle, true);
    }

    public final int getLocalPort() throws IOException {
        ensureOpen();
        return NativeNetwork.port(handle, true);
    }

    public final int getMaximumLength() throws IOException {
        ensureOpen();
        return MAXIMUM_LENGTH;
    }

    public final int getNominalLength() throws IOException {
        ensureOpen();
        return 548;
    }

    public final Datagram newDatagram(int size) throws IOException {
        return newDatagram(size, destination);
    }

    public final Datagram newDatagram(int size, String address) throws IOException {
        validateSize(size);
        return newDatagram(new byte[size], size, address);
    }

    public final Datagram newDatagram(byte[] buffer, int size) throws IOException {
        return newDatagram(buffer, size, destination);
    }

    public final Datagram newDatagram(byte[] buffer, int size, String address)
            throws IOException {
        ensureOpen();
        validateSize(size);
        Datagram datagram = new DatagramObject(buffer, size);
        if (address != null) {
            datagram.setAddress(address);
        }
        return datagram;
    }

    private static void validateSize(int size) {
        if (size < 0 || size > MAXIMUM_LENGTH) {
            throw new IllegalArgumentException("Invalid datagram length");
        }
    }

    public final void send(Datagram datagram) throws IOException {
        ensureOpen();
        if (mode == Connector.READ) {
            throw new IOException("Datagram connection is read-only");
        }
        String address = datagram.getAddress();
        if (address == null || !address.startsWith("datagram:")) {
            throw new IllegalArgumentException("Missing datagram destination");
        }
        HttpUrl url = NativeNetwork.parse("datagram", address.substring("datagram:".length()));
        if (url.host == null) {
            throw new IllegalArgumentException("Missing datagram destination");
        }
        validateSize(datagram.getLength());
        NativeNetwork.send(handle, NativeNetwork.hostname(url.host), url.port,
                           datagram.getData(), datagram.getOffset(), datagram.getLength());
    }

    public final void receive(Datagram datagram) throws IOException {
        ensureOpen();
        if (mode == Connector.WRITE) {
            throw new IOException("Datagram connection is write-only");
        }
        int[] length = new int[1];
        String sender = NativeNetwork.receive(handle, datagram.getData(),
                datagram.getOffset(), datagram.getLength(), length);
        datagram.setAddress(sender);
        datagram.setLength(length[0]);
    }

    public final void close() {
        NativeNetwork.close(handle);
        handle = 0;
    }

    protected final void finalize() {
        close();
    }
}
