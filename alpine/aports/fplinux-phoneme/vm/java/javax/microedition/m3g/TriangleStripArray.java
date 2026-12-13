// SPDX-License-Identifier: GPL-2.0-only
package javax.microedition.m3g;

public class TriangleStripArray extends IndexBuffer {
    final int minIndex;
    final int maxIndex;
    final int[] vertexRanges;

    public TriangleStripArray(int firstIndex, int[] lengths) {
        if (lengths == null) throw new NullPointerException();
        if (lengths.length == 0) {
            throw new IllegalArgumentException("triangle strip length");
        }
        if (firstIndex < 0) {
            throw new IndexOutOfBoundsException("triangle strip index");
        }
        long total = 0;
        strips = new int[lengths.length];
        for (int i = 0; i < strips.length; i++) {
            int length = lengths[i];
            if (length < 3) {
                throw new IllegalArgumentException("triangle strip length");
            }
            total += length;
            strips[i] = length;
        }
        if (firstIndex + total > 65535) {
            throw new IndexOutOfBoundsException("triangle strip index");
        }
        int count = (int) total;
        indices = new int[count];
        for (int i = 0; i < count; i++) {
            indices[i] = firstIndex + i;
        }
        minIndex = firstIndex;
        maxIndex = firstIndex + count - 1;
        vertexRanges = null;
    }

    public TriangleStripArray(int[] indices, int[] lengths) {
        if (indices == null || lengths == null) throw new NullPointerException();
        if (lengths.length == 0) {
            throw new IllegalArgumentException("triangle strip length");
        }
        strips = new int[lengths.length];
        long total = 0;
        for (int i = 0; i < strips.length; i++) {
            int length = lengths[i];
            if (length < 3) {
                throw new IllegalArgumentException("triangle strip length");
            }
            total += length;
            if (total > indices.length) {
                throw new IllegalArgumentException("triangle strip length");
            }
            strips[i] = length;
        }
        for (int i = 0; i < indices.length; i++) {
            int index = indices[i];
            if (index < 0 || index > 65535) {
                throw new IndexOutOfBoundsException("triangle strip index");
            }
        }
        this.indices = new int[(int) total];
        int smallest = 65535;
        int largest = -1;
        for (int i = 0; i < this.indices.length; i++) {
            int index = indices[i];
            this.indices[i] = index;
            smallest = Math.min(smallest, index);
            largest = Math.max(largest, index);
        }
        minIndex = smallest;
        maxIndex = largest;
        vertexRanges = findVertexRanges();
    }

    // Each pair is a half-open range. Null selects the whole min/max interval.
    private int[] findVertexRanges() {
        int span = maxIndex - minIndex + 1;
        if (span < 16) return null;

        int[] used = new int[(span + 31) >>> 5];
        for (int i = 0; i < indices.length; i++) {
            int offset = indices[i] - minIndex;
            used[offset >>> 5] |= 1 << (offset & 31);
        }

        int ranges = 1, unused = 0;
        boolean previous = true;
        for (int i = 1; i < span; i++) {
            boolean present = usesVertex(used, i);
            if (!present) unused++;
            if (present && !previous) ranges++;
            previous = present;
        }
        // Keep short or lightly gapped spans on one continuous loop.
        if (unused < 4 * ranges) return null;

        int[] bounds = new int[2 * ranges];
        bounds[0] = minIndex;
        int next = 1;
        previous = true;
        for (int i = 1; i < span; i++) {
            boolean present = usesVertex(used, i);
            if (present != previous) bounds[next++] = minIndex + i;
            previous = present;
        }
        bounds[next] = maxIndex + 1;
        return bounds;
    }

    private static boolean usesVertex(int[] used, int offset) {
        return (used[offset >>> 5] & (1 << (offset & 31))) != 0;
    }

    Object3D newCopy() {
        return new TriangleStripArray(indices, strips);
    }
}
