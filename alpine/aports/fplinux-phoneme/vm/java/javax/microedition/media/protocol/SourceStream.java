/* SPDX-License-Identifier: GPL-2.0-only */
package javax.microedition.media.protocol;

import java.io.IOException;
import javax.microedition.media.Controllable;

/** One elementary media stream supplied by a DataSource. */
public interface SourceStream extends Controllable {
    int NOT_SEEKABLE = 0;
    int SEEKABLE_TO_START = 1;
    int RANDOM_ACCESSIBLE = 2;

    ContentDescriptor getContentDescriptor();

    long getContentLength();

    int read(byte[] buffer, int offset, int length) throws IOException;

    int getTransferSize();

    long seek(long where) throws IOException;

    long tell();

    int getSeekType();
}
