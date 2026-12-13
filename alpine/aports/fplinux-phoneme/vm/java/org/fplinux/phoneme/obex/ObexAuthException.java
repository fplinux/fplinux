// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import javax.obex.*;

import java.io.IOException;

/** Authentication failure that does not by itself close the transport. */
final class ObexAuthException extends IOException {

    ObexAuthException(String message) {
        super(message);
    }
}
