package org.fplinux.phoneme.obex;

/**
 * Shared close state for every HeaderSet issued by one OBEX connection.
 *
 * A session owns one instance and passes it to the sets it hands to the
 * application. Closing the underlying transport closes the lifetime, so
 * getHeader() and getHeaderList() fail after the connection is closed without
 * the session retaining every issued set.
 */
final class HeaderSetLifetime {

    private volatile boolean closed;

    boolean isClosed() {
        return closed;
    }

    void close() {
        closed = true;
    }
}
