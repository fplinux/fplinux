// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import java.io.IOException;

/**
 * A header value cannot fit the two-byte OBEX header length field.
 *
 * <p>This is a local encoding failure, not a transport failure. The session
 * remains reusable when a caller handles it.</p>
 */
final class ObexHeaderSizeException extends IOException {

    ObexHeaderSizeException(String message) {
        super(message);
    }
}
