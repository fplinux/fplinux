// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.socket;

import java.io.IOException;
import javax.microedition.io.ServerSocketConnection;
import javax.microedition.io.StreamConnection;

final class Listener implements ServerSocketConnection {
    private final int mode;
    private int handle;

    Listener(int handle, int mode) {
        this.handle = handle;
        this.mode = mode;
    }

    public StreamConnection acceptAndOpen() throws IOException {
        int accepted = NativeNetwork.accept(handle);
        try {
            return new Protocol(accepted, mode);
        } catch (IOException e) {
            NativeNetwork.close(accepted);
            throw e;
        } catch (OutOfMemoryError e) {
            NativeNetwork.close(accepted);
            throw e;
        }
    }

    public String getLocalAddress() throws IOException {
        return NativeNetwork.address(handle, true);
    }

    public int getLocalPort() throws IOException {
        return NativeNetwork.port(handle, true);
    }

    public void close() {
        NativeNetwork.close(handle);
        handle = 0;
    }

    protected void finalize() {
        close();
    }
}
