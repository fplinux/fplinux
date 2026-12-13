// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.btl2cap;

import javax.bluetooth.BluetoothConnectionException;
import javax.bluetooth.L2CAPConnection;

/**
 * A validated {@code btl2cap:} target, parsed after the scheme and colon.
 *
 * <p>Client: {@code //<12 hex>:<4 hex PSM>} with optional
 * ReceiveMTU/TransmitMTU, authenticate, encrypt and master. Server:
 * {@code //localhost:<uuid>} with the same MTU/security parameters plus
 * name and authorize.  The PSM is never reinterpreted as a UUID and the
 * server UUID is never reinterpreted as a PSM.</p>
 *
 * <p>This is the product-package adapter for the already-reviewed transport
 * URL grammar. A server {@code authorize=true} becomes a Java/BCC accept
 * gate; {@code master=true} is still rejected because the transport cannot
 * guarantee the role.</p>
 */
final class L2capUrl {
    static final int SECURITY_AUTH = 1;
    static final int SECURITY_ENCRYPT = 2;

    private static final int PSM_MIN = 0x1001;
    private static final int MTU_MAX = 0xFFFF;

    final boolean server;
    final String peer;
    final int psm;
    final String uuid;
    final String name;
    final int security;
    final boolean authorize;
    final boolean master;
    final int receiveMtu;
    final int transmitMtu;

    private L2capUrl(boolean server, String peer, int psm, String uuid,
            String name, int security, boolean authorize, boolean master,
            int receiveMtu, int transmitMtu) {
        this.server = server;
        this.peer = peer;
        this.psm = psm;
        this.uuid = uuid;
        this.name = name;
        this.security = security;
        this.authorize = authorize;
        this.master = master;
        this.receiveMtu = receiveMtu;
        this.transmitMtu = transmitMtu;
    }

    static L2capUrl parse(String text) throws BluetoothConnectionException {
        if (text == null || !text.startsWith("//")) {
            throw new IllegalArgumentException(
                    "btl2cap connection must start with //");
        }
        String remainder = text.substring(2);
        int parametersAt = remainder.indexOf(';');
        String target = parametersAt < 0
                ? remainder : remainder.substring(0, parametersAt);
        String parameters = parametersAt < 0
                ? null : remainder.substring(parametersAt);
        if (target.length() == 0) {
            throw new IllegalArgumentException("missing btl2cap target");
        }

        int colon = target.indexOf(':');
        if (colon <= 0 || colon == target.length() - 1) {
            throw new IllegalArgumentException(
                    "btl2cap target must be host:value");
        }
        if (target.indexOf(':', colon + 1) >= 0) {
            throw new IllegalArgumentException(
                    "btl2cap target has more than one colon");
        }
        String host = target.substring(0, colon);
        String value = target.substring(colon + 1);
        boolean server = host.equalsIgnoreCase("localhost");
        String peer = server ? null : parseAddress(host);
        int psm = server ? -1 : parsePsm(value);
        String uuid = server ? parseUuid(value) : null;

        boolean authenticate = false;
        boolean authenticateSeen = false;
        boolean encrypt = false;
        boolean encryptSeen = false;
        boolean authorize = false;
        boolean authorizeSeen = false;
        boolean master = false;
        boolean masterSeen = false;
        int receiveMtu = -1;
        boolean receiveSeen = false;
        int transmitMtu = -1;
        boolean transmitSeen = false;
        String name = null;

        if (parameters != null) {
            int index = 0;
            int count = 0;
            while (index < parameters.length()) {
                if (parameters.charAt(index) != ';') {
                    throw new IllegalArgumentException(
                            "malformed btl2cap parameter list");
                }
                int next = parameters.indexOf(';', index + 1);
                int end = next < 0 ? parameters.length() : next;
                String part = parameters.substring(index + 1, end);
                int equals = part.indexOf('=');
                if (part.length() == 0) {
                    throw new IllegalArgumentException(
                            "empty btl2cap parameter");
                }
                if (equals <= 0 || equals == part.length() - 1) {
                    throw new IllegalArgumentException(
                            "btl2cap parameter must be name=value: " + part);
                }
                if (part.indexOf('=', equals + 1) >= 0) {
                    throw new IllegalArgumentException(
                            "btl2cap parameter has more than one '=': "
                            + part);
                }
                String key = part.substring(0, equals);
                String parameterValue = part.substring(equals + 1);
                if (!isAlpha(key)) {
                    throw new IllegalArgumentException(
                            "btl2cap parameter name is not alphabetic: "
                            + key);
                }
                count++;
                if (key.equalsIgnoreCase("authenticate")) {
                    if (authenticateSeen) {
                        throw duplicate(key);
                    }
                    authenticateSeen = true;
                    authenticate = parseBoolean(parameterValue);
                } else if (key.equalsIgnoreCase("encrypt")) {
                    if (encryptSeen) {
                        throw duplicate(key);
                    }
                    encryptSeen = true;
                    encrypt = parseBoolean(parameterValue);
                } else if (key.equalsIgnoreCase("master")) {
                    if (masterSeen) {
                        throw duplicate(key);
                    }
                    masterSeen = true;
                    master = parseBoolean(parameterValue);
                } else if (key.equalsIgnoreCase("authorize")) {
                    if (!server) {
                        throw new BluetoothConnectionException(
                                BluetoothConnectionException
                                        .UNACCEPTABLE_PARAMS,
                                "authorize is not allowed in a client URL");
                    }
                    if (authorizeSeen) {
                        throw duplicate(key);
                    }
                    authorizeSeen = true;
                    authorize = parseBoolean(parameterValue);
                } else if (key.equalsIgnoreCase("receiveMTU")) {
                    if (receiveSeen) {
                        throw duplicate(key);
                    }
                    receiveSeen = true;
                    receiveMtu = parseMtu(parameterValue);
                } else if (key.equalsIgnoreCase("transmitMTU")) {
                    if (transmitSeen) {
                        throw duplicate(key);
                    }
                    transmitSeen = true;
                    transmitMtu = parseMtu(parameterValue);
                } else if (key.equalsIgnoreCase("name")) {
                    if (!server) {
                        throw new IllegalArgumentException(
                                "name is not allowed in a client URL");
                    }
                    if (name != null) {
                        throw duplicate(key);
                    }
                    name = parseName(parameterValue);
                } else {
                    throw new IllegalArgumentException(
                            "unknown btl2cap parameter: " + key);
                }
                index = end;
            }
            if (count > (server ? 7 : 5)) {
                throw new IllegalArgumentException(
                        "too many btl2cap parameters: " + count);
            }
        }

        if (authenticateSeen && !authenticate && (encrypt || authorize)) {
            throw new BluetoothConnectionException(
                    BluetoothConnectionException.UNACCEPTABLE_PARAMS,
                    "encrypt=true or authorize=true conflicts with "
                            + "authenticate=false");
        }
        if (authorize && !authenticateSeen) {
            authenticate = true;
        }
        if (receiveSeen && receiveMtu < L2CAPConnection.MINIMUM_MTU) {
            throw new BluetoothConnectionException(
                    BluetoothConnectionException.UNACCEPTABLE_PARAMS,
                    "explicit ReceiveMTU must be at least 48");
        }
        if (master) {
            throw new BluetoothConnectionException(
                    BluetoothConnectionException.UNACCEPTABLE_PARAMS,
                    "master=true is not supported");
        }
        if (server && name == null) {
            name = "FPLinux L2CAP Service";
        }

        int security = 0;
        if (authenticate || encrypt || authorize) {
            security = SECURITY_AUTH;
        }
        if (encrypt) {
            security |= SECURITY_ENCRYPT;
        }
        return new L2capUrl(server, peer, psm, uuid, name, security,
                authorize, master, receiveMtu, transmitMtu);
    }

    boolean hasReceiveMtu() {
        return receiveMtu >= 0;
    }

    boolean hasTransmitMtu() {
        return transmitMtu >= 0;
    }

    private static String parseAddress(String text) {
        if (text.length() != 12) {
            throw new IllegalArgumentException(
                    "Bluetooth address must be exactly 12 hex digits");
        }
        return uppercaseHex(text, "Bluetooth address");
    }

    private static String parseUuid(String text) {
        int length = text.length();
        if (length < 1 || length > 32) {
            throw new IllegalArgumentException(
                    "service UUID must have 1..32 hex digits");
        }
        return uppercaseHex(text, "service UUID");
    }

    private static String uppercaseHex(String text, String what) {
        StringBuffer normalized = new StringBuffer(text.length());
        for (int i = 0; i < text.length(); i++) {
            char c = text.charAt(i);
            if (!isHex(c)) {
                throw new IllegalArgumentException(what + " is not hexadecimal");
            }
            normalized.append(c >= 'a' && c <= 'f'
                    ? (char) (c - 'a' + 'A') : c);
        }
        return normalized.toString();
    }

    private static int parsePsm(String text) {
        if (text.length() != 4) {
            throw new IllegalArgumentException(
                    "PSM must be exactly four hex digits");
        }
        int value = 0;
        for (int i = 0; i < 4; i++) {
            char c = text.charAt(i);
            if (!isHex(c)) {
                throw new IllegalArgumentException("PSM is not hexadecimal");
            }
            value = (value << 4) | hexValue(c);
        }
        if (value < PSM_MIN) {
            throw new IllegalArgumentException("PSM must be at least 0x1001");
        }
        if ((value & 0xFF) % 2 == 0) {
            throw new IllegalArgumentException(
                    "least significant PSM byte must be odd");
        }
        if (((value >>> 8) & 0xFF) % 2 != 0) {
            throw new IllegalArgumentException(
                    "most significant PSM byte must be even");
        }
        return value;
    }

    private static int parseMtu(String text) {
        if (text.length() == 0) {
            throw new IllegalArgumentException("MTU is empty");
        }
        int value = 0;
        for (int i = 0; i < text.length(); i++) {
            char c = text.charAt(i);
            if (c < '0' || c > '9') {
                throw new IllegalArgumentException(
                        "MTU is not decimal: " + text);
            }
            value = value * 10 + (c - '0');
            if (value > MTU_MAX) {
                throw new IllegalArgumentException(
                        "MTU is not a 16-bit value");
            }
        }
        return value;
    }

    private static String parseName(String text) {
        if (text.length() == 0 || text.length() > 255) {
            throw new IllegalArgumentException("service name length");
        }
        for (int i = 0; i < text.length(); i++) {
            char c = text.charAt(i);
            if (!(isAlpha(c) || (c >= '0' && c <= '9') || c == ' '
                    || c == '-' || c == '_')) {
                throw new IllegalArgumentException(
                        "service name character: " + c);
            }
        }
        return text;
    }

    private static boolean parseBoolean(String text) {
        if (text.equalsIgnoreCase("true")) {
            return true;
        }
        if (text.equalsIgnoreCase("false")) {
            return false;
        }
        throw new IllegalArgumentException(
                "boolean parameter must be true or false: " + text);
    }

    private static boolean isAlpha(String text) {
        for (int i = 0; i < text.length(); i++) {
            if (!isAlpha(text.charAt(i))) {
                return false;
            }
        }
        return text.length() > 0;
    }

    private static boolean isAlpha(char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    }

    private static boolean isHex(char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')
                || (c >= 'A' && c <= 'F');
    }

    private static int hexValue(char c) {
        if (c >= '0' && c <= '9') {
            return c - '0';
        }
        if (c >= 'a' && c <= 'f') {
            return c - 'a' + 10;
        }
        return c - 'A' + 10;
    }

    private static IllegalArgumentException duplicate(String key) {
        return new IllegalArgumentException(
                "parameter appears more than once: " + key);
    }
}
