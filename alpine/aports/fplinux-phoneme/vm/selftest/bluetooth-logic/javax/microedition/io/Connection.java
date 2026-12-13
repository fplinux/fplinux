// SPDX-License-Identifier: GPL-2.0-only
package javax.microedition.io;

import java.io.IOException;

/** Host-side compile stub; the ARM VM uses the MIDP Connection. */
public interface Connection {
    void close() throws IOException;
}
