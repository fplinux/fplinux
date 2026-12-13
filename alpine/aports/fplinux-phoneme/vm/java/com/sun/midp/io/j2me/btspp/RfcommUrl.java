// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.btspp;

import java.io.IOException;
import javax.bluetooth.BluetoothConnectionException;

/**
 * A validated RFCOMM connection URL.
 *
 * <p>Client: {@code btspp://<12 hex>:<1..30>} with optional
 * authenticate/encrypt/master. Server: {@code btspp://localhost:<uuid>} with
 * optional name/authenticate/encrypt/authorize/master. The server UUID is a
 * short 1..8 digit UUID or a full 32-digit UUID.</p>
 */
final class RfcommUrl {
    static final int SECURITY_AUTH = 1;
    static final int SECURITY_ENCRYPT = 2;

    final boolean server;
    final String peer;
    final int channel;
    final String uuid;
    final String name;
    final int security;
    final boolean authorize;

    private RfcommUrl(boolean server, String peer, int channel, String uuid,
            String name, int security, boolean authorize) {
        this.server = server;
        this.peer = peer;
        this.channel = channel;
        this.uuid = uuid;
        this.name = name;
        this.security = security;
        this.authorize = authorize;
    }

    static RfcommUrl parse(String text) throws IOException {
        if (text == null || !text.startsWith("//")) {
            throw new IllegalArgumentException(
                    "btspp connection must start with //");
        }
        String remainder = text.substring(2);
        int parametersAt = remainder.indexOf(';');
        String target = parametersAt < 0
                ? remainder : remainder.substring(0, parametersAt);
        String parameters = parametersAt < 0
                ? null : remainder.substring(parametersAt);
        if (target.length() == 0) {
            throw new IllegalArgumentException("missing btspp target");
        }

        int colon = target.indexOf(':');
        if (colon <= 0 || colon == target.length() - 1) {
            throw new IllegalArgumentException("btspp target must be host:value");
        }
        if (target.indexOf(':', colon + 1) >= 0) {
            throw new IllegalArgumentException(
                    "btspp target has more than one colon");
        }
        String host = target.substring(0, colon);
        String value = target.substring(colon + 1);
        boolean server = host.equalsIgnoreCase("localhost");
        String peer = server ? null : parseAddress(host);
        int channel = server ? 0 : parseChannel(value);
        String uuid = server ? parseUuid(value) : null;

        boolean authenticate = false;
        boolean authenticateSeen = false;
        boolean encrypt = false;
        boolean encryptSeen = false;
        boolean authorize = false;
        boolean authorizeSeen = false;
        boolean master = false;
        boolean masterSeen = false;
        String name = null;

        if (parameters != null) {
            int index = 0;
            int count = 0;
            while (index < parameters.length()) {
                if (parameters.charAt(index) != ';') {
                    throw new IllegalArgumentException(
                            "malformed btspp parameter list");
                }
                int next = parameters.indexOf(';', index + 1);
                int end = next < 0 ? parameters.length() : next;
                String part = parameters.substring(index + 1, end);
                int equals = part.indexOf('=');
                if (part.length() == 0) {
                    throw new IllegalArgumentException("empty btspp parameter");
                }
                if (equals <= 0 || equals == part.length() - 1) {
                    throw new IllegalArgumentException(
                            "btspp parameter must be name=value: " + part);
                }
                if (part.indexOf('=', equals + 1) >= 0) {
                    throw new IllegalArgumentException(
                            "btspp parameter has more than one '=': " + part);
                }
                String key = part.substring(0, equals);
                String parameterValue = part.substring(equals + 1);
                if (!isAlpha(key)) {
                    throw new IllegalArgumentException(
                            "btspp parameter name is not alphabetic: " + key);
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
                                BluetoothConnectionException.UNACCEPTABLE_PARAMS,
                                "authorize is not allowed in a client URL");
                    }
                    if (authorizeSeen) {
                        throw duplicate(key);
                    }
                    authorizeSeen = true;
                    authorize = parseBoolean(parameterValue);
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
                            "unknown btspp parameter: " + key);
                }
                index = end;
            }
            if (count > (server ? 5 : 3)) {
                throw new IllegalArgumentException(
                        "too many btspp parameters: " + count);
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
        if (master) {
            throw new BluetoothConnectionException(
                    BluetoothConnectionException.UNACCEPTABLE_PARAMS,
                    "master=true is not supported");
        }
        if (server && name == null) {
            name = "FPLinux Service";
        }

        int security = 0;
        if (authenticate || encrypt || authorize) {
            security = SECURITY_AUTH;
        }
        if (encrypt) {
            security |= SECURITY_ENCRYPT;
        }
        return new RfcommUrl(server, peer, channel, uuid, name, security,
                authorize);
    }

    private static String parseAddress(String text) {
        if (text.length() != 12) {
            throw new IllegalArgumentException(
                    "Bluetooth address must be exactly 12 hex digits");
        }
        return uppercaseHex(text, 12, "Bluetooth address");
    }

    private static String parseUuid(String text) {
        int length = text.length();
        if (length < 1 || length > 32) {
            throw new IllegalArgumentException(
                    "service UUID must have 1..32 hex digits");
        }
        return uppercaseHex(text, length, "service UUID");
    }

    private static String uppercaseHex(String text, int length, String what) {
        StringBuffer normalized = new StringBuffer(length);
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

    private static int parseChannel(String text) {
        if (text.length() == 0) {
            throw new IllegalArgumentException("RFCOMM channel is empty");
        }
        if (text.length() > 2) {
            throw new IllegalArgumentException(
                    "RFCOMM channel must have 1 or 2 decimal digits");
        }
        int value = 0;
        for (int i = 0; i < text.length(); i++) {
            char c = text.charAt(i);
            if (c < '0' || c > '9') {
                throw new IllegalArgumentException(
                        "RFCOMM channel is not decimal: " + text);
            }
            value = value * 10 + (c - '0');
        }
        if (value < 1 || value > 30) {
            throw new IllegalArgumentException("RFCOMM channel must be 1..30");
        }
        return value;
    }

    private static String parseName(String text) {
        if (text.length() == 0 || text.length() > 255) {
            throw new IllegalArgumentException("service name length");
        }
        for (int i = 0; i < text.length(); i++) {
            char c = text.charAt(i);
            if (!(isAlpha(c) || (c >= '0' && c <= '9') || c == ' ' ||
                    c == '-' || c == '_')) {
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

    private static IllegalArgumentException duplicate(String key) {
        return new IllegalArgumentException(
                "parameter appears more than once: " + key);
    }
}
