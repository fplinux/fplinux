// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.canvas;

import java.io.ByteArrayOutputStream;

// Synthetic M3G and PNG fixtures for the Loader regressions. The M3G arrays
// were generated with an independent serializer and checked for section
// lengths, Adler32 checksums, chunk order, and object references.
final class M3gLoaderFixtures {
    private M3gLoaderFixtures() {}

    private static final byte[] PNG_SIGNATURE = {
        (byte) 0x89, 'P', 'N', 'G', 13, 10, 26, 10,
    };
    private static final byte[] IHDR = { 'I', 'H', 'D', 'R' };
    private static final byte[] PLTE = { 'P', 'L', 'T', 'E' };
    private static final byte[] tRNS = { 't', 'R', 'N', 'S' };
    private static final byte[] IDAT = { 'I', 'D', 'A', 'T' };
    private static final byte[] IEND = { 'I', 'E', 'N', 'D' };
    // LIGHT_PARAMETERS: 110 bytes
    static final byte[] LIGHT_PARAMETERS = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, 110, 0, 0,
        0, 116, 101, 115, 116, 0, 107, 2, 48, 15, 0, 68, 0, 0, 0, 55,
        0, 0, 0, 12, 50, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 1, 1, -1, -1, -1, -1, -1, 0, 0, 0,
        0, 64, 0, 0, 64, 64, 0, 0, -128, 64, 10, 20, 30, -125, 0, 0,
        64, 63, 0, 0, -16, 65, 0, 0, -32, 64, -58, 10, 114, 0,
    };

    // BAD_LIGHT_MODE: 110 bytes
    static final byte[] BAD_LIGHT_MODE = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, 110, 0, 0,
        0, 116, 101, 115, 116, 0, 107, 2, 48, 15, 0, 68, 0, 0, 0, 55,
        0, 0, 0, 12, 50, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 1, 1, -1, -1, -1, -1, -1, 0, 0, 0,
        0, 64, 0, 0, 64, 64, 0, 0, -128, 64, 10, 20, 30, -1, 0, 0,
        64, 63, 0, 0, -16, 65, 0, 0, -32, 64, 66, 11, -66, 6,
    };

    // BAD_LIGHT_ATTENUATION: 110 bytes
    static final byte[] BAD_LIGHT_ATTENUATION = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, 110, 0, 0,
        0, 116, 101, 115, 116, 0, 107, 2, 48, 15, 0, 68, 0, 0, 0, 55,
        0, 0, 0, 12, 50, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 1, 1, -1, -1, -1, -1, -1, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 10, 20, 30, -125, 0, 0,
        64, 63, 0, 0, -16, 65, 0, 0, -32, 64, 70, 9, 35, -30,
    };

    // BAD_BOOLEAN: 110 bytes
    static final byte[] BAD_BOOLEAN = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, 110, 0, 0,
        0, 116, 101, 115, 116, 0, 107, 2, 48, 15, 0, 68, 0, 0, 0, 55,
        0, 0, 0, 12, 50, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 2, 1, -1, -1, -1, -1, -1, 0, 0, 0,
        0, 64, 0, 0, 64, 64, 0, 0, -128, 64, 10, 20, 30, -125, 0, 0,
        64, 63, 0, 0, -16, 65, 0, 0, -32, 64, -57, 10, -106, 0,
    };

    // BAD_FLOAT_INFINITY: 110 bytes
    static final byte[] BAD_FLOAT_INFINITY = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, 110, 0, 0,
        0, 116, 101, 115, 116, 0, 107, 2, 48, 15, 0, 68, 0, 0, 0, 55,
        0, 0, 0, 12, 50, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 1, 1, -1, -1, -1, -1, -1, 0, 0, 0,
        0, 64, 0, 0, 64, 64, 0, 0, -128, 64, 10, 20, 30, -125, 0, 0,
        -128, 127, 0, 0, -16, 65, 0, 0, -32, 64, 70, 11, 50, 5,
    };

    // BAD_FLOAT_NEGATIVE_ZERO: 110 bytes
    static final byte[] BAD_FLOAT_NEGATIVE_ZERO = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, 110, 0, 0,
        0, 116, 101, 115, 116, 0, 107, 2, 48, 15, 0, 68, 0, 0, 0, 55,
        0, 0, 0, 12, 50, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 1, 1, -1, -1, -1, -1, -1, 0, 0, 0,
        0, 64, 0, 0, 64, 64, 0, 0, -128, 64, 10, 20, 30, -125, 0, 0,
        0, -128, 0, 0, -16, 65, 0, 0, -32, 64, -57, 10, 59, 0,
    };

    // MUTABLE_IMAGE: 82 bytes
    static final byte[] MUTABLE_IMAGE = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, 82, 0, 0,
        0, 116, 101, 115, 116, 0, 79, 2, 52, 14, 0, 40, 0, 0, 0, 27,
        0, 0, 0, 10, 22, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 99, 1, 2, 0, 0, 0, 2, 0, 0, 0, -52, 0,
        42, 16,
    };

    // BAD_IMAGE_FORMAT: 93 bytes
    static final byte[] BAD_IMAGE_FORMAT = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, 93, 0, 0,
        0, 116, 101, 115, 116, 0, 90, 2, -105, 14, 0, 51, 0, 0, 0, 38,
        0, 0, 0, 10, 33, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 95, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0,
        0, 0, 3, 0, 0, 0, 0, 0, 0, -23, 0, -40, 29,
    };

    // BAD_POLYGON: 78 bytes
    static final byte[] BAD_POLYGON = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, 78, 0, 0,
        0, 116, 101, 115, 116, 0, 75, 2, 16, 14, 0, 36, 0, 0, 0, 23,
        0, 0, 0, 8, 18, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, -91, -88, 0, 0, 0, -93, 1, 6, 15,
    };

    // BAD_LAYER: 93 bytes
    static final byte[] BAD_LAYER = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, 93, 0, 0,
        0, 116, 101, 115, 116, 0, 90, 2, -105, 14, 0, 51, 0, 0, 0, 38,
        0, 0, 0, 3, 33, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 100, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, -30, 0, 0, 29,
    };

    // BAD_BLENDING: 86 bytes
    static final byte[] BAD_BLENDING = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, 86, 0, 0,
        0, 116, 101, 115, 116, 0, 83, 2, 88, 14, 0, 44, 0, 0, 0, 31,
        0, 0, 0, 6, 26, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 112, 0, 17, 15,
    };

    // BAD_KEYFRAME: 103 bytes
    static final byte[] BAD_KEYFRAME = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, 103, 0, 0,
        0, 116, 101, 115, 116, 0, 100, 2, -15, 14, 0, 61, 0, 0, 0, 48,
        0, 0, 0, 19, 43, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, -64, 0, 10, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 120, 1, 122, 58,
    };

    // BAD_KEYFRAME_RANGE: 111 bytes
    static final byte[] BAD_KEYFRAME_RANGE = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, 111, 0, 0,
        0, 116, 101, 115, 116, 0, 108, 2, 57, 15, 0, 69, 0, 0, 0, 56,
        0, 0, 0, 19, 51, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, -80, -64, 0, 10, 0, 0, 0, 0, 0, 0, 0, 5,
        0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 1, 0, 0, 0, 0, 0, -128, 63, 6, 3, -119, 104,
    };

    // INVALID_VERTEXBUFFER: 132 bytes
    static final byte[] INVALID_VERTEXBUFFER = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, -124, 0, 0,
        0, 116, 101, 115, 116, 0, -127, 2, -10, 15, 0, 90, 0, 0, 0, 77,
        0, 0, 0, 20, 19, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 1, 2, 0, 1, 0, 1, 2, 21, 48, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, -1, -1, -1,
        2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, -128, 63, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        -40, 5, -51, -27,
    };

    // FORWARD_REFERENCE: 116 bytes
    static final byte[] FORWARD_REFERENCE = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, 116, 0, 0,
        0, 116, 101, 115, 116, 0, 113, 2, 102, 15, 0, 74, 0, 0, 0, 61,
        0, 0, 0, 3, 33, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 8, 18, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -96, -91, -88, 0, 0, 0,
        -74, 2, 110, 56,
    };

    // BAD_TYPE_REFERENCE: 125 bytes
    static final byte[] BAD_TYPE_REFERENCE = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, 125, 0, 0,
        0, 116, 101, 115, 116, 0, 122, 2, -73, 15, 0, 83, 0, 0, 0, 70,
        0, 0, 0, 13, 30, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12,
        13, 0, 0, -96, 65, 1, 9, 30, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, -1, -1, -1, -1, -1,
        0, 1, 0, 0, 0, 2, 0, 0, 0, 41, 7, -21, -85,
    };

    // ABSENT_CAMERA_WORLD: 94 bytes
    static final byte[] ABSENT_CAMERA_WORLD = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, 94, 0, 0,
        0, 116, 101, 115, 116, 0, 91, 2, -96, 14, 0, 52, 0, 0, 0, 39,
        0, 0, 0, 22, 34, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 1, 1, -1, -1, -1, -1, -1, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -111, 5, -122, 104,
    };

    // KEYFRAME_OUT_OF_ORDER: 111 bytes
    static final byte[] KEYFRAME_OUT_OF_ORDER = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, 111, 0, 0,
        0, 116, 101, 115, 116, 0, 108, 2, 57, 15, 0, 69, 0, 0, 0, 56,
        0, 0, 0, 19, 51, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, -80, -64, 0, 100, 0, 0, 0, 0, 0, 0, 0, 1,
        0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 100, 0, 0, 0, 0,
        0, -128, 63, 0, 0, 0, 0, 0, 0, 0, 64, -1, 3, 49, -127,
    };

    // GROUP_WITH_WORLD: 129 bytes
    static final byte[] GROUP_WITH_WORLD = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, -127, 0, 0,
        0, 116, 101, 115, 116, 0, 126, 2, -37, 15, 0, 87, 0, 0, 0, 74,
        0, 0, 0, 22, 34, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 1, 1, -1, -1, -1, -1, -1, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 9, 30, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, -1,
        -1, -1, -1, -1, 0, 1, 0, 0, 0, 2, 0, 0, 0, -2, 10, 114,
        -126,
    };

    // BAD_BACKGROUND_IMAGE: 136 bytes
    static final byte[] BAD_BACKGROUND_IMAGE = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, -120, 0, 0,
        0, 116, 101, 115, 116, 0, -123, 2, 26, 16, 0, 94, 0, 0, 0, 81,
        0, 0, 0, 10, 31, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 97, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0,
        0, 0, 1, 0, 0, 0, -128, 4, 40, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 2, 0, 0, 0,
        32, 32, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 1, 0,
        0, 0, 1, 1, 57, 2, 108, -122,
    };

    // NULL_TEXCOORD: 153 bytes
    static final byte[] NULL_TEXCOORD = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, -103, 0, 0,
        0, 116, 101, 115, 116, 0, -106, 2, -77, 16, 0, 111, 0, 0, 0, 98,
        0, 0, 0, 20, 20, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 1, 3, 0, 1, 0, 1, 2, 3, 21, 68, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, -1, -1,
        -1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, -128, 63, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, -128, 63, -37, 6, 40, 117,
    };

    // TEXCOORD_2D_UNUSED_BIAS: 177 bytes
    static final byte[] TEXCOORD_2D_UNUSED_BIAS = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, -79, 0, 0,
        0, 116, 101, 115, 116, 0, -82, 2, -117, 17, 0, -121, 0, 0, 0, 122,
        0, 0, 0, 20, 20, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 1, 3, 0, 1, 0, 1, 2, 3, 20, 19, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 0,
        1, 0, 1, 2, 21, 68, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, -1, -1, -1, -1, 2, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -128, 63, 0, 0, 0,
        0, 0, 0, 0, 0, 1, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, -96, 64, 0, 0, -128, 63, 28, 8, -86,
        -69,
    };

    // BAD_TEXTURE_DIMENSIONS: 139 bytes
    static final byte[] BAD_TEXTURE_DIMENSIONS = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, -117, 0, 0,
        0, 116, 101, 115, 116, 0, -120, 2, 53, 16, 0, 97, 0, 0, 0, 84,
        0, 0, 0, 10, 48, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 99, 0, 3, 0, 0, 0, 2, 0, 0, 0, 0, 0,
        0, 0, 18, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 17, 26, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0,
        0, 0, -29, -15, -15, -48, -46, -2, 5, 124, -124,
    };

    // EMPTY_SCENE: 55 bytes
    static final byte[] EMPTY_SCENE = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, 55, 0, 0,
        0, 116, 101, 115, 116, 0, 52, 2, 65, 13, 0, 13, 0, 0, 0, 0,
        0, 0, 0, 14, 0, 113, 0,
    };

    // 2x2 images; each PNG uses one uncompressed zlib block.
    static byte[] luminance(boolean transparency) {
        byte[] raw = { 0, 0, (byte) 128, 0, (byte) 255, 64 };
        return png(0, raw, null, transparency ? new byte[] { 0, 0 } : null);
    }

    static byte[] rgb(boolean transparency) {
        byte[] raw = {
            0, (byte) 255, 0, 0, 0, (byte) 255, 0,
            0, 0, 0, (byte) 255, (byte) 255, (byte) 255, (byte) 255,
        };
        byte[] transparent = { 0, (byte) 255, 0, 0, 0, 0 };
        return png(2, raw, null, transparency ? transparent : null);
    }

    static byte[] indexed(boolean transparency) {
        byte[] raw = { 0, 0, 1, 0, 1, 0 };
        byte[] palette = { (byte) 255, 0, 0, 0, (byte) 255, 0 };
        return png(3, raw, palette, transparency ? new byte[] { 0, (byte) 255 } : null);
    }

    static byte[] luminanceAlpha() {
        byte[] raw = {
            0, 0, (byte) 255, (byte) 128, (byte) 128,
            0, (byte) 255, (byte) 255, 64, 0,
        };
        return png(4, raw, null, null);
    }

    static byte[] rgba() {
        byte[] raw = {
            0, (byte) 255, 0, 0, (byte) 255, 0, (byte) 255, 0, (byte) 255,
            0, 0, 0, (byte) 255, (byte) 255, (byte) 255, (byte) 255, (byte) 255,
            (byte) 255,
        };
        return png(6, raw, null, null);
    }

    static byte[] grayscaleTransparent() {
        return png(1, 1, 0, new byte[] { 0, 0 }, null, new byte[] { 0, 0 });
    }

    static byte[] grayscaleOpaque() {
        return png(1, 1, 0, new byte[] { 0, (byte) 128 }, null, new byte[] { 0, 0 });
    }

    private static byte[] png(int colorType, byte[] raw, byte[] palette,
                              byte[] transparency) {
        return png(2, 2, colorType, raw, palette, transparency);
    }

    private static byte[] png(int width, int height, int colorType, byte[] raw,
                              byte[] palette, byte[] transparency) {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        out.write(PNG_SIGNATURE, 0, PNG_SIGNATURE.length);
        byte[] header = new byte[13];
        putInt(header, 0, width);
        putInt(header, 4, height);
        header[8] = 8;
        header[9] = (byte) colorType;
        chunk(out, IHDR, header);
        if (palette != null) chunk(out, PLTE, palette);
        if (transparency != null) chunk(out, tRNS, transparency);
        byte[] compressed = deflate(raw);
        chunk(out, IDAT, compressed);
        chunk(out, IEND, new byte[0]);
        return out.toByteArray();
    }

    private static void chunk(ByteArrayOutputStream out, byte[] type, byte[] data) {
        byte[] header = new byte[8];
        putInt(header, 0, data.length);
        System.arraycopy(type, 0, header, 4, 4);
        out.write(header, 0, header.length);
        out.write(data, 0, data.length);
        byte[] checksum = new byte[4];
        putInt(checksum, 0, crc32(type, data));
        out.write(checksum, 0, checksum.length);
    }

    private static int crc32(byte[] first, byte[] second) {
        int crc = -1;
        crc = updateCrc(crc, first);
        crc = updateCrc(crc, second);
        return ~crc;
    }

    private static int updateCrc(int crc, byte[] data) {
        for (int i = 0; i < data.length; i++) {
            crc ^= data[i] & 255;
            for (int bit = 0; bit < 8; bit++) {
                crc = (crc >>> 1) ^ ((crc & 1) != 0 ? 0xedb88320 : 0);
            }
        }
        return crc;
    }

    private static byte[] deflate(byte[] raw) {
        int blocks = (raw.length + 65534) / 65535;
        if (blocks == 0) blocks = 1;
        byte[] out = new byte[2 + raw.length + 5 * blocks + 4];
        out[0] = 0x78;
        out[1] = 0x01;
        int position = 2, offset = 0;
        do {
            int count = Math.min(65535, raw.length - offset);
            boolean last = offset + count == raw.length;
            out[position++] = (byte) (last ? 1 : 0);
            out[position++] = (byte) count;
            out[position++] = (byte) (count >>> 8);
            int complement = ~count;
            out[position++] = (byte) complement;
            out[position++] = (byte) (complement >>> 8);
            System.arraycopy(raw, offset, out, position, count);
            position += count;
            offset += count;
        } while (offset < raw.length);
        int adler = adler32(raw);
        out[position++] = (byte) (adler >>> 24);
        out[position++] = (byte) (adler >>> 16);
        out[position++] = (byte) (adler >>> 8);
        out[position++] = (byte) adler;
        return out;
    }

    private static int adler32(byte[] data) {
        int a = 1, b = 0;
        for (int i = 0; i < data.length; i++) {
            a = (a + (data[i] & 255)) % 65521;
            b = (b + a) % 65521;
        }
        return b << 16 | a;
    }

    private static void putInt(byte[] target, int offset, int value) {
        target[offset] = (byte) (value >>> 24);
        target[offset + 1] = (byte) (value >>> 16);
        target[offset + 2] = (byte) (value >>> 8);
        target[offset + 3] = (byte) value;
    }
}
