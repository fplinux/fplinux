package org.fplinux.phoneme.obex;

import javax.obex.*;

import java.io.IOException;
import java.util.Vector;

/**
 * Concrete HeaderSet implementation shared by client and server code.
 *
 * This class is package-private. It is not part of the public API.
 */
final class HeaderSetImpl implements HeaderSet {

    static final int MODE_CLIENT = 0;
    static final int MODE_SERVER = 1;
    static final int MODE_REPLY = 2;

    private static final int AUTH_CHALLENGE = 0x4D;
    private static final int AUTH_RESPONSE = 0x4E;
    private static final int CONNECTION_ID = 0xCB;

    private final int mode;
    private final Vector headers;
    private final HeaderSetLifetime lifetime;
    private final boolean applicationCreated;
    private int responseCode;
    private boolean invalidated;
    private long connectionID;
    private byte[] receivedAuthChallenge;
    private byte[] receivedAuthResponse;
    private AuthChallenge pendingChallenge;

    HeaderSetImpl(int mode) {
        this(mode, null, false);
    }

    HeaderSetImpl(int mode, HeaderSetLifetime lifetime) {
        this(mode, lifetime, false);
    }

    HeaderSetImpl(int mode, HeaderSetLifetime lifetime,
            boolean applicationCreated) {
        if (mode != MODE_CLIENT && mode != MODE_SERVER && mode != MODE_REPLY) {
            throw new IllegalArgumentException("invalid HeaderSet mode");
        }
        this.mode = mode;
        this.headers = new Vector();
        this.lifetime = lifetime == null
                ? new HeaderSetLifetime() : lifetime;
        this.applicationCreated = applicationCreated;
        this.responseCode = -1;
        this.connectionID = -1L;
    }

    public void setHeader(int headerID, Object headerValue) {
        if (headerValue == null) {
            removeHeader(headerID);
            return;
        }
        Object prepared = HeaderCodec.prepareValue(headerID, headerValue);
        for (int i = 0; i < headers.size(); i++) {
            HeaderEntry entry = (HeaderEntry) headers.elementAt(i);
            if (entry.id == headerID) {
                entry.value = prepared;
                return;
            }
        }
        headers.addElement(new HeaderEntry(headerID, prepared));
    }

    public Object getHeader(int headerID) throws IOException {
        checkOpen();
        HeaderCodec.validateHeaderId(headerID);
        HeaderEntry entry = findHeader(headerID);
        return entry == null ? null : HeaderCodec.copyValue(entry.value);
    }

    public int[] getHeaderList() throws IOException {
        checkOpen();
        if (headers.size() == 0) {
            return null;
        }
        int[] out = new int[headers.size()];
        for (int i = 0; i < headers.size(); i++) {
            out[i] = ((HeaderEntry) headers.elementAt(i)).id;
        }
        return out;
    }

    public void createAuthenticationChallenge(String realm, boolean userID,
            boolean access) {
        if (realm != null) {
            try {
                if (ObexAuth.encodeRealm(realm).length > 0xFF) {
                    throw new IllegalArgumentException("authentication realm "
                            + "does not fit in a one-byte TLV length");
                }
            } catch (IOException e) {
                throw new IllegalArgumentException("authentication realm "
                        + "cannot be encoded: " + e.getMessage());
            }
        }
        pendingChallenge = new AuthChallenge(realm, userID, access);
    }

    public int getResponseCode() throws IOException {
        if (mode == MODE_REPLY && responseCode >= 0) {
            return responseCode;
        }
        checkOpen();
        throw new IOException("response code is not available on this "
                + "HeaderSet");
    }

    void setResponseCodeInternal(int code) {
        if (code < 0 || code > 0xFF) {
            throw new IllegalArgumentException("response code out of range");
        }
        responseCode = code;
    }

    void importPacket(ObexPacket packet) throws IOException {
        checkOpen();
        Vector received = packet.getHeaders();
        for (int i = 0; i < received.size(); i++) {
            ObexHeader header = (ObexHeader) received.elementAt(i);
            int id = header.getId();
            if (HeaderCodec.isPublic(id)) {
                setHeader(id, HeaderCodec.decodeValue(id, header.getValue()));
            } else if (id == CONNECTION_ID) {
                byte[] value = header.getValue();
                if (value.length != 4) {
                    throw new IOException("Connection ID must contain four bytes");
                }
                connectionID = ((long) (value[0] & 0xFF) << 24)
                        | ((long) (value[1] & 0xFF) << 16)
                        | ((long) (value[2] & 0xFF) << 8)
                        | (value[3] & 0xFF);
            } else if (id == AUTH_CHALLENGE) {
                receivedAuthChallenge = HeaderCodec.cloneBytes(header.getValue());
            } else if (id == AUTH_RESPONSE) {
                receivedAuthResponse = HeaderCodec.cloneBytes(header.getValue());
            }
        }
        if (mode == MODE_REPLY) {
            responseCode = packet.getCode();
        }
    }

    Vector toObexHeaders(byte[] challengeNonce) throws IOException {
        checkOpen();
        Vector out = new Vector();
        for (int i = 0; i < headers.size(); i++) {
            HeaderEntry entry = (HeaderEntry) headers.elementAt(i);
            out.addElement(new ObexHeader(entry.id,
                    HeaderCodec.encodeValue(entry.id, entry.value)));
        }
        if (pendingChallenge != null) {
            if (challengeNonce == null) {
                throw new IOException("authentication challenge requires a "
                        + "secure nonce source");
            }
            byte[] challenge = ObexAuth.encodeChallenge(challengeNonce,
                    pendingChallenge.realm, pendingChallenge.userID,
                    pendingChallenge.access);
            out.addElement(new ObexHeader(AUTH_CHALLENGE, challenge));
        }
        return out;
    }

    boolean hasPendingAuthenticationChallenge() {
        return pendingChallenge != null;
    }

    String getAuthenticationRealm() {
        return pendingChallenge == null ? null : pendingChallenge.realm;
    }

    boolean isAuthenticationUserIdRequired() {
        return pendingChallenge != null && pendingChallenge.userID;
    }

    boolean isAuthenticationFullAccess() {
        return pendingChallenge != null && pendingChallenge.access;
    }

    long getConnectionIDInternal() {
        return connectionID;
    }

    byte[] getReceivedAuthChallenge() {
        return receivedAuthChallenge == null
                ? null : HeaderCodec.cloneBytes(receivedAuthChallenge);
    }

    byte[] getReceivedAuthResponse() {
        return receivedAuthResponse == null
                ? null : HeaderCodec.cloneBytes(receivedAuthResponse);
    }

    void invalidate() {
        invalidated = true;
    }

    boolean usesLifetime(HeaderSetLifetime candidate) {
        return lifetime == candidate;
    }

    boolean isApplicationCreated() {
        return applicationCreated;
    }

    private void removeHeader(int headerID) {
        HeaderCodec.validateHeaderId(headerID);
        for (int i = 0; i < headers.size(); i++) {
            if (((HeaderEntry) headers.elementAt(i)).id == headerID) {
                headers.removeElementAt(i);
                return;
            }
        }
    }

    private HeaderEntry findHeader(int headerID) {
        for (int i = 0; i < headers.size(); i++) {
            HeaderEntry entry = (HeaderEntry) headers.elementAt(i);
            if (entry.id == headerID) {
                return entry;
            }
        }
        return null;
    }

    private void checkOpen() throws IOException {
        if (invalidated || lifetime.isClosed()) {
            throw new IOException("HeaderSet has been closed");
        }
    }

    private static final class HeaderEntry {
        final int id;
        Object value;

        HeaderEntry(int id, Object value) {
            this.id = id;
            this.value = value;
        }
    }

    private static final class AuthChallenge {
        final String realm;
        final boolean userID;
        final boolean access;

        AuthChallenge(String realm, boolean userID, boolean access) {
            this.realm = realm;
            this.userID = userID;
            this.access = access;
        }
    }
}
