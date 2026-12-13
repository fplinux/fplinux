// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import javax.obex.*;

import java.io.IOException;

/**
 * A local packet/header encoding failure, distinct from a transport failure.
 * The session remains reusable after this exception.
 */
final class ObexLocalException extends IOException {

    ObexLocalException(String message) {
        super(message);
    }
}
