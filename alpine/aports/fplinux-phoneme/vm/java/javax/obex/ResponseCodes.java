// SPDX-License-Identifier: GPL-2.0-only
package javax.obex;

/**
 * Defines the response codes an OBEX server may return.
 */
public class ResponseCodes {

    private ResponseCodes() {
    }

    /** OBEX database full. */
    public static final int OBEX_DATABASE_FULL = 0xE0;

    /** OBEX database locked. */
    public static final int OBEX_DATABASE_LOCKED = 0xE1;

    /** HTTP accepted. */
    public static final int OBEX_HTTP_ACCEPTED = 0xA2;

    /** HTTP bad gateway. */
    public static final int OBEX_HTTP_BAD_GATEWAY = 0xD2;

    /** HTTP bad method. */
    public static final int OBEX_HTTP_BAD_METHOD = 0xC5;

    /** HTTP bad request. */
    public static final int OBEX_HTTP_BAD_REQUEST = 0xC0;

    /** HTTP conflict. */
    public static final int OBEX_HTTP_CONFLICT = 0xC9;

    /** HTTP created. */
    public static final int OBEX_HTTP_CREATED = 0xA1;

    /** HTTP entity too large. */
    public static final int OBEX_HTTP_ENTITY_TOO_LARGE = 0xCD;

    /** HTTP forbidden. */
    public static final int OBEX_HTTP_FORBIDDEN = 0xC3;

    /** HTTP gateway timeout. */
    public static final int OBEX_HTTP_GATEWAY_TIMEOUT = 0xD4;

    /** HTTP gone. */
    public static final int OBEX_HTTP_GONE = 0xCA;

    /** HTTP internal error. */
    public static final int OBEX_HTTP_INTERNAL_ERROR = 0xD0;

    /** HTTP length required. */
    public static final int OBEX_HTTP_LENGTH_REQUIRED = 0xCB;

    /** HTTP moved permanently. */
    public static final int OBEX_HTTP_MOVED_PERM = 0xB1;

    /** HTTP moved temporarily. */
    public static final int OBEX_HTTP_MOVED_TEMP = 0xB2;

    /** HTTP multiple choices. */
    public static final int OBEX_HTTP_MULT_CHOICE = 0xB0;

    /** HTTP not acceptable. */
    public static final int OBEX_HTTP_NOT_ACCEPTABLE = 0xC6;

    /** HTTP not authoritative. */
    public static final int OBEX_HTTP_NOT_AUTHORITATIVE = 0xA3;

    /** HTTP not found. */
    public static final int OBEX_HTTP_NOT_FOUND = 0xC4;

    /** HTTP not implemented. */
    public static final int OBEX_HTTP_NOT_IMPLEMENTED = 0xD1;

    /** HTTP not modified. */
    public static final int OBEX_HTTP_NOT_MODIFIED = 0xB4;

    /** HTTP no content. */
    public static final int OBEX_HTTP_NO_CONTENT = 0xA4;

    /** HTTP OK. */
    public static final int OBEX_HTTP_OK = 0xA0;

    /** HTTP partial content. */
    public static final int OBEX_HTTP_PARTIAL = 0xA6;

    /** HTTP payment required. */
    public static final int OBEX_HTTP_PAYMENT_REQUIRED = 0xC2;

    /** HTTP precondition failed. */
    public static final int OBEX_HTTP_PRECON_FAILED = 0xCC;

    /** HTTP proxy authentication required. */
    public static final int OBEX_HTTP_PROXY_AUTH = 0xC7;

    /** HTTP request too large. */
    public static final int OBEX_HTTP_REQ_TOO_LARGE = 0xCE;

    /** HTTP reset. */
    public static final int OBEX_HTTP_RESET = 0xA5;

    /** HTTP see other. */
    public static final int OBEX_HTTP_SEE_OTHER = 0xB3;

    /** HTTP timeout. */
    public static final int OBEX_HTTP_TIMEOUT = 0xC8;

    /** HTTP unauthorized. */
    public static final int OBEX_HTTP_UNAUTHORIZED = 0xC1;

    /** HTTP unavailable. */
    public static final int OBEX_HTTP_UNAVAILABLE = 0xD3;

    /** HTTP unsupported type. */
    public static final int OBEX_HTTP_UNSUPPORTED_TYPE = 0xCF;

    /** HTTP use proxy. */
    public static final int OBEX_HTTP_USE_PROXY = 0xB5;

    /** HTTP version not supported. */
    public static final int OBEX_HTTP_VERSION = 0xD5;
}
