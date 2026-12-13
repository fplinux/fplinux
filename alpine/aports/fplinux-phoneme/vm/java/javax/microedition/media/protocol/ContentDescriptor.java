/* SPDX-License-Identifier: GPL-2.0-only */
package javax.microedition.media.protocol;

/** A media content type reported by a SourceStream. */
public class ContentDescriptor {
    private final String contentType;

    /**
     * Creates a descriptor for the given content type. A null type means
     * that the content type is unknown.
     */
    public ContentDescriptor(String contentType) {
        this.contentType = contentType;
    }

    /** Returns the content type, or null when it is unknown. */
    public String getContentType() {
        return contentType;
    }
}
