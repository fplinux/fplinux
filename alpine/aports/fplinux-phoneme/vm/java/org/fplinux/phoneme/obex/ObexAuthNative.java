// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import javax.obex.*;

import java.io.IOException;

/**
 * Production primitive backed by the phoneME native layer.
 *
 * The native implementation uses getrandom() for entropy and the existing
 * phoneME mbedTLS static link for MD5. It is compiled into the phoneME image
 * as KNI natives; no Java digest provider, platform digest class or weak random
 * source is used.
 */
final class ObexAuthNative implements ObexAuthPrimitive {

    ObexAuthNative() {
    }

    public void fillRandom(byte[] target) throws IOException {
        if (target == null) {
            throw new NullPointerException("target");
        }
        nativeFillRandom(target);
    }

    public void digest(byte[] data, byte[] target) throws IOException {
        if (data == null) {
            throw new NullPointerException("data");
        }
        if (target == null) {
            throw new NullPointerException("target");
        }
        if (target.length != ObexAuthEngine.NONCE_LENGTH) {
            throw new IllegalArgumentException("digest target must contain "
                    + ObexAuthEngine.NONCE_LENGTH + " bytes");
        }
        nativeDigest(data, target);
    }

    private static native void nativeFillRandom(byte[] target)
            throws IOException;

    private static native void nativeDigest(byte[] data, byte[] target)
            throws IOException;
}
