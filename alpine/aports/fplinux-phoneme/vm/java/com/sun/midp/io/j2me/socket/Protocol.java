// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.socket;

import java.io.IOException;
import javax.microedition.io.Connection;
import javax.microedition.io.Connector;
import javax.microedition.io.SocketConnection;
import com.sun.midp.io.ConnectionBaseAdapter;
import com.sun.midp.io.HttpUrl;
import com.sun.midp.security.Permissions;
import com.sun.midp.security.SecurityToken;

public class Protocol extends ConnectionBaseAdapter implements SocketConnection {
    private final Object reader = new Object();
    private final Object writer = new Object();
    private final String scheme;
    private int handle;

    public final Connection openPrim(String name, int mode, boolean timeouts)
            throws IOException {
        return open(name, mode);
    }

    public final Connection openPrim(SecurityToken token, String name)
            throws IOException {
        token.checkIfPermissionAllowed(Permissions.MIDP);
        return open(name, Connector.READ_WRITE);
    }

    private Connection open(String name, int mode)
            throws IOException {
        initStreamConnection(mode);
        HttpUrl url = NativeNetwork.parse(scheme, name);
        if (url.host == null) {
            if (!"socket".equals(scheme)) {
                throw new IllegalArgumentException("Missing server address");
            }
            return new Listener(NativeNetwork.bind(Math.max(0, url.port), false), mode);
        }

        String host = NativeNetwork.hostname(url.host);
        handle = connect(host, url.port);
        return this;
    }

    Protocol(int handle, int mode) throws IOException {
        this();
        initStreamConnection(mode);
        this.handle = handle;
    }

    public Protocol() {
        this("socket");
    }

    Protocol(String scheme) {
        this.scheme = scheme;
    }

    public final void initStreamConnection(int mode) throws IOException {
        super.initStreamConnection(mode);
        if (mode == Connector.READ) {
            maxOStreams = 0;
        } else if (mode == Connector.WRITE) {
            maxIStreams = 0;
        }
    }

    int connect(String host, int port) throws IOException {
        return NativeNetwork.connect(host, port);
    }

    protected int readBytes(byte[] data, int offset, int count) throws IOException {
        synchronized (reader) {
            if (iStreams == 0) {
                throw new IOException("Input stream closed");
            }
            return NativeNetwork.transfer(handle, data, offset, count, false);
        }
    }

    protected int writeBytes(byte[] data, int offset, int count) throws IOException {
        synchronized (writer) {
            if (oStreams == 0) {
                throw new IOException("Output stream closed");
            }
            return NativeNetwork.transfer(handle, data, offset, count, true);
        }
    }

    public int available() throws IOException {
        return NativeNetwork.available(handle);
    }

    protected void notifyClosedInput() {
        NativeNetwork.closeStream(handle, false);
    }

    protected void notifyClosedOutput() {
        NativeNetwork.closeStream(handle, true);
    }

    protected void disconnect() {
        NativeNetwork.close(handle);
        handle = 0;
    }

    protected void finalize() {
        NativeNetwork.close(handle);
    }

    public String getAddress() throws IOException {
        ensureOpen();
        return NativeNetwork.address(handle, false);
    }

    public int getPort() throws IOException {
        ensureOpen();
        return NativeNetwork.port(handle, false);
    }

    public String getLocalAddress() throws IOException {
        ensureOpen();
        return NativeNetwork.address(handle, true);
    }

    public int getLocalPort() throws IOException {
        ensureOpen();
        return NativeNetwork.port(handle, true);
    }

    public int getSocketOption(byte option) throws IOException {
        ensureOpen();
        return NativeNetwork.getOption(handle, option);
    }

    public void setSocketOption(byte option, int value) throws IOException {
        ensureOpen();
        NativeNetwork.setOption(handle, option, value);
    }
}
