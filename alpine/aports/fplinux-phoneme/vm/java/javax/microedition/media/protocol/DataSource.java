/* SPDX-License-Identifier: GPL-2.0-only */
package javax.microedition.media.protocol;

import java.io.IOException;
import javax.microedition.media.Control;
import javax.microedition.media.Controllable;

/**
 * A media protocol handler that supplies one or more SourceStreams. A
 * DataSource is connected by Manager.createPlayer(DataSource) when the
 * application has not already connected it.
 */
public abstract class DataSource implements Controllable {
    private final String locator;

    /** Creates a source for the given locator; null means no locator. */
    public DataSource(String locator) {
        this.locator = locator;
    }

    /** Returns the locator passed to the constructor, or null. */
    public String getLocator() {
        return locator;
    }

    public abstract String getContentType();

    public abstract void connect() throws IOException;

    public abstract void disconnect();

    public abstract void start() throws IOException;

    public abstract void stop() throws IOException;

    public abstract SourceStream[] getStreams();

    public abstract Control[] getControls();

    public abstract Control getControl(String controlType);
}
