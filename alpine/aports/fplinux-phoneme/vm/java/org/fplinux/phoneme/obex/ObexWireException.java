// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import javax.obex.*;

import java.io.IOException;

/**
 * Signals a malformed or out-of-bounds OBEX packet.
 */
final class ObexWireException extends IOException {

    ObexWireException(String message) {
        super(message);
    }
}
