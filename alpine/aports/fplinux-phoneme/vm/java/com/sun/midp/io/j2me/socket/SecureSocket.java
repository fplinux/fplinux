// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.socket;

import java.io.IOException;
import javax.microedition.io.SecureConnection;
import javax.microedition.io.SecurityInfo;
import javax.microedition.pki.Certificate;
import javax.microedition.pki.CertificateException;

public class SecureSocket extends Protocol implements SecureConnection {
    private SecurityInfo securityInfo;

    protected SecureSocket() {
        super("ssl");
    }

    final int connect(String host, int port) throws IOException {
        int handle = super.connect(host, port);
        boolean connected = false;
        try {
            int reason = handshake(handle, host);
            Certificate cert = getText(handle, 0) == null ? null : new PeerCertificate(handle);
            if (reason != 0) {
                throw new CertificateException(cert, (byte) reason);
            }
            securityInfo = new SessionInfo(cert, getText(handle, 5), getText(handle, 6));
            connected = true;
            return handle;
        } finally {
            if (!connected) {
                NativeNetwork.close(handle);
            }
        }
    }

    public final SecurityInfo getSecurityInfo() throws IOException {
        ensureOpen();
        return securityInfo;
    }

    private static native int handshake(int handle, String host) throws IOException;
    private static native String getText(int handle, int field);
    private static native long getDate(int handle, boolean notAfter);

    private static final class SessionInfo implements SecurityInfo {
        private final Certificate certificate;
        private final String version;
        private final String cipher;

        SessionInfo(Certificate certificate, String version, String cipher) {
            this.certificate = certificate;
            this.version = version;
            this.cipher = cipher;
        }

        public Certificate getServerCertificate() { return certificate; }
        public String getProtocolName() { return "TLS"; }
        public String getProtocolVersion() { return version; }
        public String getCipherSuite() { return cipher; }
    }

    private static final class PeerCertificate implements Certificate {
        private final String subject;
        private final String issuer;
        private final String version;
        private final String signature;
        private final String serial;
        private final long notBefore;
        private final long notAfter;

        PeerCertificate(int handle) {
            subject = getText(handle, 0);
            issuer = getText(handle, 1);
            version = getText(handle, 2);
            signature = getText(handle, 3);
            serial = getText(handle, 4);
            notBefore = getDate(handle, false);
            notAfter = getDate(handle, true);
        }

        public String getSubject() { return subject; }
        public String getIssuer() { return issuer; }
        public String getType() { return "X.509"; }
        public String getVersion() { return version; }
        public String getSigAlgName() { return signature; }
        public String getSerialNumber() { return serial; }
        public long getNotBefore() { return notBefore; }
        public long getNotAfter() { return notAfter; }
    }
}
