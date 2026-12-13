// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.obex;

import javax.obex.*;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.util.Vector;

/**
 * OBEX authentication TLV helpers.
 *
 * IrOBEX 1.2 sections 3.5.1 and 3.5.2 define the relevant wire rules:
 * Options is optional and defaults to zero (full access, no User ID), bit 1
 * means read-only, the Realm value begins with an IrLMP character-set octet,
 * the response Nonce is optional, and a User ID is at most 20 bytes.
 *
 * This class never generates a nonce and never computes or verifies MD5. The
 * caller must supply a 16-byte nonce from a secure backend and, for
 * verification, a digest backend. These functions are package-private and are
 * not exposed as OBEX session success paths.
 */
final class ObexAuth {

    static final int CHARSET_ASCII = 0x00;
    static final int CHARSET_ISO_8859_1 = 0x01;
    static final int CHARSET_UNICODE = 0xFF;
    static final int MAX_USER_ID = 20;

    private static final int TAG_CHALLENGE = 0x00;
    private static final int TAG_OPTIONS = 0x01;
    private static final int TAG_REALM = 0x02;
    private static final int TAG_DIGEST = 0x00;
    private static final int TAG_USER_ID = 0x01;
    private static final int TAG_NONCE = 0x02;

    private static final int OPTION_USER_ID = 0x01;
    private static final int OPTION_READ_ONLY = 0x02;

    private ObexAuth() {
    }

    static byte[] encodeChallenge(byte[] nonce, String realm, boolean userID,
            boolean access) throws IOException {
        requireLength(nonce, 16, "challenge nonce");
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        writeTlv(out, TAG_CHALLENGE, nonce);
        int options = 0;
        if (userID) {
            options |= OPTION_USER_ID;
        }
        if (!access) {
            options |= OPTION_READ_ONLY;
        }
        if (options != 0) {
            writeTlv(out, TAG_OPTIONS, new byte[] { (byte) options });
        }
        if (realm != null) {
            byte[] encoded = encodeRealm(realm);
            if (encoded.length > 0xFF) {
                throw new IOException("authentication realm is too large");
            }
            writeTlv(out, TAG_REALM, encoded);
        }
        return out.toByteArray();
    }

    static Challenge decodeChallenge(byte[] data) throws IOException {
        Vector tlvs = parseTlvs(data);
        byte[] nonce = null;
        int options = 0;
        String realm = null;
        for (int i = 0; i < tlvs.size(); i++) {
            Tlv tlv = (Tlv) tlvs.elementAt(i);
            if (tlv.tag == TAG_CHALLENGE) {
                requireLength(tlv.value, 16, "challenge nonce");
                nonce = tlv.value;
            } else if (tlv.tag == TAG_OPTIONS) {
                if (tlv.value.length != 1) {
                    throw new IOException("authentication options must contain "
                            + "one byte");
                }
                options = tlv.value[0] & 0xFF;
            } else if (tlv.tag == TAG_REALM) {
                realm = decodeRealm(tlv.value);
            }
        }
        if (nonce == null) {
            throw new IOException("authentication challenge is missing a "
                    + "nonce");
        }
        return new Challenge(nonce, realm, (options & OPTION_USER_ID) != 0,
                (options & OPTION_READ_ONLY) == 0);
    }

    static byte[] encodeResponse(byte[] digest, byte[] userName, byte[] nonce)
            throws IOException {
        requireLength(digest, 16, "authentication digest");
        if (userName != null && userName.length > MAX_USER_ID) {
            throw new IOException("authentication user name exceeds "
                    + MAX_USER_ID + " bytes");
        }
        if (nonce != null) {
            requireLength(nonce, 16, "challenge nonce");
        }
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        writeTlv(out, TAG_DIGEST, digest);
        if (userName != null) {
            writeTlv(out, TAG_USER_ID, userName);
        }
        if (nonce != null) {
            writeTlv(out, TAG_NONCE, nonce);
        }
        return out.toByteArray();
    }

    static Response decodeResponse(byte[] data) throws IOException {
        Vector tlvs = parseTlvs(data);
        byte[] digest = null;
        byte[] userName = null;
        byte[] nonce = null;
        for (int i = 0; i < tlvs.size(); i++) {
            Tlv tlv = (Tlv) tlvs.elementAt(i);
            if (tlv.tag == TAG_DIGEST) {
                requireLength(tlv.value, 16, "authentication digest");
                digest = tlv.value;
            } else if (tlv.tag == TAG_USER_ID) {
                if (tlv.value.length > MAX_USER_ID) {
                    throw new IOException("authentication user name exceeds "
                            + MAX_USER_ID + " bytes");
                }
                userName = tlv.value;
            } else if (tlv.tag == TAG_NONCE) {
                requireLength(tlv.value, 16, "challenge nonce");
                nonce = tlv.value;
            }
        }
        if (digest == null) {
            throw new IOException("authentication response is missing a "
                    + "digest");
        }
        return new Response(digest, userName, nonce);
    }

    static byte[] encodeRealm(String realm) throws IOException {
        boolean ascii = true;
        boolean latin1 = true;
        for (int i = 0; i < realm.length(); i++) {
            char c = realm.charAt(i);
            if (c == 0) {
                throw new IOException("authentication realm contains NUL");
            }
            if (c > 0x7F) {
                ascii = false;
            }
            if (c > 0xFF) {
                latin1 = false;
            }
        }
        int charset;
        byte[] payload;
        if (ascii) {
            charset = CHARSET_ASCII;
            payload = new byte[realm.length()];
            for (int i = 0; i < realm.length(); i++) {
                payload[i] = (byte) realm.charAt(i);
            }
        } else if (latin1) {
            charset = CHARSET_ISO_8859_1;
            payload = new byte[realm.length()];
            for (int i = 0; i < realm.length(); i++) {
                payload[i] = (byte) realm.charAt(i);
            }
        } else {
            charset = CHARSET_UNICODE;
            payload = new byte[realm.length() * 2];
            for (int i = 0; i < realm.length(); i++) {
                char c = realm.charAt(i);
                payload[i * 2] = (byte) (c >> 8);
                payload[i * 2 + 1] = (byte) c;
            }
        }
        byte[] out = new byte[payload.length + 1];
        out[0] = (byte) charset;
        System.arraycopy(payload, 0, out, 1, payload.length);
        if (out.length > 0xFF) {
            throw new IOException("authentication realm is too large");
        }
        return out;
    }

    static String decodeRealm(byte[] value) {
        if (value == null || value.length == 0) {
            return "";
        }
        int charset = value[0] & 0xFF;
        int length = value.length - 1;
        StringBuffer out = new StringBuffer(length);
        if (charset == CHARSET_ASCII) {
            for (int i = 0; i < length; i++) {
                int c = value[i + 1] & 0xFF;
                if (c > 0x7F) {
                    return "";
                }
                out.append((char) c);
            }
            return out.toString();
        }
        if (charset == CHARSET_ISO_8859_1) {
            for (int i = 0; i < length; i++) {
                out.append((char) (value[i + 1] & 0xFF));
            }
            return out.toString();
        }
        if (charset == CHARSET_UNICODE) {
            if ((length & 1) != 0) {
                return "";
            }
            for (int i = 0; i < length; i += 2) {
                int c = ((value[i + 1] & 0xFF) << 8)
                        | (value[i + 2] & 0xFF);
                out.append((char) c);
            }
            return out.toString();
        }
        return "";
    }

    static Vector parseTlvs(byte[] data) throws IOException {
        Vector out = new Vector();
        int position = 0;
        while (position < data.length) {
            if (position + 2 > data.length) {
                throw new IOException("truncated authentication TLV");
            }
            int tag = data[position] & 0xFF;
            int length = data[position + 1] & 0xFF;
            position += 2;
            if (position + length > data.length) {
                throw new IOException("authentication TLV overruns header");
            }
            byte[] value = new byte[length];
            System.arraycopy(data, position, value, 0, length);
            out.addElement(new Tlv(tag, value));
            position += length;
        }
        return out;
    }

    private static void writeTlv(ByteArrayOutputStream out, int tag,
            byte[] value) throws IOException {
        if (tag < 0 || tag > 0xFF) {
            throw new IOException("authentication tag out of range");
        }
        if (value.length > 0xFF) {
            throw new IOException("authentication TLV is too large");
        }
        out.write(tag);
        out.write(value.length);
        out.write(value, 0, value.length);
    }

    private static void requireLength(byte[] value, int expected, String name)
            throws IOException {
        if (value == null || value.length != expected) {
            throw new IOException(name + " must contain " + expected
                    + " bytes");
        }
    }

    static final class Tlv {
        final int tag;
        final byte[] value;

        Tlv(int tag, byte[] value) {
            this.tag = tag;
            this.value = value;
        }
    }

    static final class Challenge {
        final byte[] nonce;
        final String realm;
        final boolean userID;
        final boolean access;

        Challenge(byte[] nonce, String realm, boolean userID, boolean access) {
            this.nonce = HeaderCodec.cloneBytes(nonce);
            this.realm = realm;
            this.userID = userID;
            this.access = access;
        }
    }

    static final class Response {
        final byte[] digest;
        final byte[] userName;
        final byte[] nonce;

        Response(byte[] digest, byte[] userName, byte[] nonce) {
            this.digest = HeaderCodec.cloneBytes(digest);
            this.userName = userName == null
                    ? null : HeaderCodec.cloneBytes(userName);
            this.nonce = nonce == null
                    ? null : HeaderCodec.cloneBytes(nonce);
        }
    }
}
