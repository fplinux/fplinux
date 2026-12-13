// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth;

import java.io.IOException;

/**
 * Canonical text form of a Bluetooth device address.
 *
 * <p>Native peer accessors return the six bytes read from the live endpoint.
 * The transport converts them to 12 uppercase hexadecimal digits. A missing
 * or malformed value is a transport failure, not an application argument
 * error, so it becomes {@link IOException}.</p>
 */
public final class BluetoothAddress {
    private BluetoothAddress() {
    }

    public static String normalize(String address) throws IOException {
        if (address == null) {
            throw new IOException("Bluetooth peer address is unavailable");
        }
        if (address.length() != 12) {
            throw new IOException("invalid Bluetooth peer address length");
        }
        char[] text = new char[12];
        for (int i = 0; i < 12; i++) {
            char c = address.charAt(i);
            if (c >= '0' && c <= '9') {
                text[i] = c;
            } else if (c >= 'a' && c <= 'f') {
                text[i] = (char) (c - 'a' + 'A');
            } else if (c >= 'A' && c <= 'F') {
                text[i] = c;
            } else {
                throw new IOException("invalid Bluetooth peer address digit");
            }
        }
        return new String(text);
    }
}
