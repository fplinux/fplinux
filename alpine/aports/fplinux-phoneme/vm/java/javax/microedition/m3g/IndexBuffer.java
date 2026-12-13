// SPDX-License-Identifier: GPL-2.0-only
package javax.microedition.m3g;

public abstract class IndexBuffer extends Object3D {
    int[] indices;
    int[] strips;

    IndexBuffer() {}

    public int getIndexCount() {
        int triangles = 0;
        for (int i = 0; i < strips.length; i++) {
            triangles += strips[i] - 2;
        }
        return triangles * 3;
    }

    public void getIndices(int[] target) {
        if (target == null) throw new NullPointerException();
        int count = getIndexCount();
        if (target.length < count) {
            throw new IllegalArgumentException("triangle strip output");
        }
        int offset = 0, output = 0;
        for (int strip = 0; strip < strips.length; strip++) {
            int length = strips[strip];
            for (int k = 0; k + 2 < length; k++) {
                int a = indices[offset + k];
                int b = indices[offset + k + 1];
                int c = indices[offset + k + 2];
                // Odd triangles of a strip wind the opposite way.
                if ((k & 1) != 0) {
                    int swap = a;
                    a = b;
                    b = swap;
                }
                target[output++] = a;
                target[output++] = b;
                target[output++] = c;
            }
            offset += length;
        }
    }
}
