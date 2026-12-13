// SPDX-License-Identifier: GPL-2.0-only
package javax.microedition.m3g;

import java.util.Hashtable;

public class VertexArray extends Object3D {
    final int vertices, components, componentSize;
    final short[] data;

    public VertexArray(int vertices, int components, int componentSize) {
        if (vertices < 1 || vertices > 65535 || components < 2 || components > 4 ||
                (componentSize != 1 && componentSize != 2)) {
            throw new IllegalArgumentException("vertex array format");
        }
        this.vertices = vertices;
        this.components = components;
        this.componentSize = componentSize;
        data = new short[vertices * components];
    }

    public int getVertexCount() {
        synchronized (STATE_LOCK) {
            return vertices;
        }
    }

    public int getComponentCount() {
        synchronized (STATE_LOCK) {
            return components;
        }
    }

    final int componentCountInternal() {
        return components;
    }

    public void set(int firstVertex, int numVertices, byte[] values) {
        if (values == null) throw new NullPointerException();
        synchronized (STATE_LOCK) {
            if (componentSize != 1) throw new IllegalStateException("vertex component size");
            int count = checkRange(firstVertex, numVertices, values.length);
            int offset = firstVertex * components;
            for (int i = 0; i < count; i++) data[offset + i] = values[i];
        }
    }

    public void set(int firstVertex, int numVertices, short[] values) {
        if (values == null) throw new NullPointerException();
        synchronized (STATE_LOCK) {
            if (componentSize != 2) throw new IllegalStateException("vertex component size");
            int count = checkRange(firstVertex, numVertices, values.length);
            System.arraycopy(values, 0, data, firstVertex * components, count);
        }
    }

    public int getComponentType() {
        synchronized (STATE_LOCK) {
            return componentSize;
        }
    }

    public void get(int firstVertex, int numVertices, byte[] values) {
        if (values == null) throw new NullPointerException();
        synchronized (STATE_LOCK) {
            if (componentSize != 1) throw new IllegalStateException("vertex component size");
            int count = checkRange(firstVertex, numVertices, values.length);
            int offset = firstVertex * components;
            for (int i = 0; i < count; i++) values[i] = (byte) data[offset + i];
        }
    }

    public void get(int firstVertex, int numVertices, short[] values) {
        if (values == null) throw new NullPointerException();
        synchronized (STATE_LOCK) {
            if (componentSize != 2) throw new IllegalStateException("vertex component size");
            int count = checkRange(firstVertex, numVertices, values.length);
            System.arraycopy(data, firstVertex * components, values, 0, count);
        }
    }

    private int checkRange(int first, int count, int length) {
        if (count < 0 || (long) count * components > length) {
            throw new IllegalArgumentException("vertex values");
        }
        if (first < 0 || (long) first + count > vertices) {
            throw new IndexOutOfBoundsException();
        }
        return count * components;
    }

    int get(int index, int axis) {
        return axis < components ? data[index * components + axis] : 0;
    }

    // Normals map linearly to [-1, 1]: the minimum integer is -1, the maximum
    // is +1, and zero is not representable exactly.
    float normalComponent(int index, int axis) {
        if (axis >= components) return 0;
        return (2f * data[index * components + axis] + 1f) /
            (componentSize == 1 ? 255f : 65535f);
    }

    Object3D newCopy() {
        return new VertexArray(vertices, components, componentSize);
    }

    void copyFields(Object3D copy, Hashtable copies) {
        super.copyFields(copy, copies);
        System.arraycopy(data, 0, ((VertexArray) copy).data, 0, data.length);
    }
}
