// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import javax.obex.*;

import java.io.IOException;

/**
 * Narrow per-connection primitive for OBEX authentication.
 *
 * Production supplies entropy and MD5 through the phoneME KNI backend. The
 * interface is package-private so a session cannot expose a configurable
 * "always succeed" implementation. Host tests supply literal vectors only.
 */
interface ObexAuthPrimitive {

    /** Fills the whole array with cryptographically secure random bytes. */
    void fillRandom(byte[] target) throws IOException;

    /** Writes the MD5 digest of data into a 16-byte target. */
    void digest(byte[] data, byte[] target) throws IOException;
}
