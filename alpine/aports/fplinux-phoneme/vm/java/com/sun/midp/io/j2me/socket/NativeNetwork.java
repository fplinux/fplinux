// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.socket;

import java.io.IOException;
import com.sun.midp.io.HttpUrl;

final class NativeNetwork {
    private NativeNetwork() {}

    static HttpUrl parse(String scheme, String name) {
        if (!name.startsWith("//")) {
            throw new IllegalArgumentException("Connection must start with //");
        }
        HttpUrl url = new HttpUrl(scheme, name);
        if (url.path != null || url.query != null || url.fragment != null ||
                (url.host != null && url.port < 1)) {
            throw new IllegalArgumentException("Invalid IP endpoint");
        }
        return url;
    }

    static String hostname(String host) {
        return host.startsWith("[") ? host.substring(1, host.length() - 1) : host;
    }

    static native int connect(String host, int port) throws IOException;
    static native int bind(int port, boolean datagram) throws IOException;
    static native int accept(int handle) throws IOException;
    static native String address(int handle, boolean local) throws IOException;
    static native int port(int handle, boolean local) throws IOException;
    static native int available(int handle) throws IOException;
    static native int getOption(int handle, byte option) throws IOException;
    static native void setOption(int handle, byte option, int value) throws IOException;
    static native int transfer(int handle, byte[] data, int offset, int count,
                               boolean write) throws IOException;
    static native void closeStream(int handle, boolean output);
    static native void close(int handle);
    static native String receive(int handle, byte[] data, int offset, int count,
                                 int[] length) throws IOException;
    static native void send(int handle, String host, int port, byte[] data,
                            int offset, int count) throws IOException;
}
