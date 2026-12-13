// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.loader;

// Test-owned serializer for the refs-only M3G files used by the byte-array
// URI tests. It writes the header and one external-reference section with the
// required Adler32 checksums.
final class M3gLoaderFiles {
    private static final byte[] SIGNATURE = {
        (byte) 0xab, 'J', 'S', 'R', '1', '8', '4', (byte) 0xbb, 13, 10, 26, 10,
    };

    private M3gLoaderFiles() {}

    static byte[] externalReference(String uri) {
        byte[] payload = new byte[uri.length() + 1];
        for (int i = 0; i < uri.length(); i++) payload[i] = (byte) uri.charAt(i);
        return file(chunk(255, payload));
    }

    private static byte[] file(byte[] objects) {
        byte[] headerData = {
            1, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 't', 'e', 's', 't', 0,
        };
        byte[] headerObject = new byte[5 + headerData.length];
        putInt(headerObject, 1, headerData.length);
        System.arraycopy(headerData, 0, headerObject, 5, headerData.length);
        byte[] headerSection = section(headerObject);
        byte[] objectSection = section(objects);
        int size = SIGNATURE.length + headerSection.length + objectSection.length;
        putInt(headerData, 3, size);
        putInt(headerData, 7, size);
        System.arraycopy(headerData, 0, headerObject, 5, headerData.length);
        headerSection = section(headerObject);
        byte[] result = new byte[size];
        System.arraycopy(SIGNATURE, 0, result, 0, SIGNATURE.length);
        System.arraycopy(headerSection, 0, result, SIGNATURE.length, headerSection.length);
        System.arraycopy(objectSection, 0, result, SIGNATURE.length + headerSection.length,
                         objectSection.length);
        return result;
    }

    private static byte[] chunk(int type, byte[] payload) {
        byte[] result = new byte[5 + payload.length];
        result[0] = (byte) type;
        putInt(result, 1, payload.length);
        System.arraycopy(payload, 0, result, 5, payload.length);
        return result;
    }

    private static byte[] section(byte[] objects) {
        byte[] body = new byte[9 + objects.length];
        putInt(body, 1, 13 + objects.length);
        putInt(body, 5, objects.length);
        System.arraycopy(objects, 0, body, 9, objects.length);
        byte[] result = new byte[body.length + 4];
        System.arraycopy(body, 0, result, 0, body.length);
        putInt(result, body.length, adler32(body));
        return result;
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
        target[offset] = (byte) value;
        target[offset + 1] = (byte) (value >>> 8);
        target[offset + 2] = (byte) (value >>> 16);
        target[offset + 3] = (byte) (value >>> 24);
    }
}
