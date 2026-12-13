// SPDX-License-Identifier: GPL-2.0-only
package javax.microedition.m3g;

import java.util.Hashtable;
import java.util.Vector;

public class MorphingMesh extends Mesh {
    private static final int ARRAYS = 5;

    private final VertexBuffer[] targets;
    private final float[] weights;

    public MorphingMesh(VertexBuffer base, VertexBuffer[] targets, IndexBuffer submesh,
                        Appearance appearance) {
        this(base, targets, new IndexBuffer[] { submesh }, new Appearance[] { appearance });
    }

    public MorphingMesh(VertexBuffer base, VertexBuffer[] targets, IndexBuffer[] submeshes,
                        Appearance[] appearances) {
        super(base, submeshes, appearances);
        if (targets == null) throw new NullPointerException();
        if (targets.length == 0) throw new IllegalArgumentException("morph targets");
        this.targets = new VertexBuffer[targets.length];
        for (int i = 0; i < targets.length; i++) {
            if (targets[i] == null) throw new NullPointerException();
            this.targets[i] = targets[i];
        }
        weights = new float[targets.length];
    }

    public VertexBuffer getMorphTarget(int index) {
        synchronized (STATE_LOCK) { return targets[index]; }
    }

    public int getMorphTargetCount() {
        synchronized (STATE_LOCK) { return targets.length; }
    }

    public void setWeights(float[] values) {
        checkWeightCount(values);
        synchronized (STATE_LOCK) {
            System.arraycopy(values, 0, weights, 0, weights.length);
        }
    }

    public void getWeights(float[] values) {
        checkWeightCount(values);
        synchronized (STATE_LOCK) {
            System.arraycopy(weights, 0, values, 0, weights.length);
        }
    }

    private void checkWeightCount(float[] values) {
        if (values == null) throw new NullPointerException();
        if (values.length < weights.length) throw new IllegalArgumentException("morph weights");
    }

    boolean animatable(int property) {
        return property == AnimationTrack.MORPH_WEIGHTS || super.animatable(property);
    }

    void animated(int property, float[] values) {
        if (property == AnimationTrack.MORPH_WEIGHTS) {
            for (int i = 0; i < weights.length; i++) {
                weights[i] = i < values.length ? values[i] : 0;
            }
        } else {
            super.animated(property, values);
        }
    }

    void prepareMorphing() {
        for (int slot = 0; slot < ARRAYS; slot++) {
            VertexArray first = array(targets[0], slot);
            for (int i = 1; i < targets.length; i++) {
                VertexArray other = array(targets[i], slot);
                if (!sameFormat(first, other)) {
                    throw new IllegalStateException("morph target vertex format");
                }
            }
            if (first != null) {
                VertexArray base = array(vertices, slot);
                if (base == null || !sameFormat(base, first)) {
                    throw new IllegalStateException("morph target vertex format");
                }
            }
        }
    }

    private static VertexArray array(VertexBuffer buffer, int slot) {
        switch (slot) {
            case 0: return buffer.positions;
            case 1: return buffer.normals;
            case 2: return buffer.colors;
            case 3: return buffer.texCoords[0];
            default: return buffer.texCoords[1];
        }
    }

    private static boolean sameFormat(VertexArray a, VertexArray b) {
        return a == b || (a != null && b != null && a.vertices == b.vertices &&
            a.components == b.components && a.componentSize == b.componentSize);
    }

    boolean hasTargetTexture(int unit) {
        return targets[0].texCoords[unit] != null;
    }

    // Homogeneous texture coordinates after morphing, the base scale/bias and
    // the full texture matrix. The target scale and bias are ignored.
    void textureCoordinates(int index, int unit, float[] scaleBias, float[] matrix,
                            double[] stq, int offset) {
        VertexArray base = vertices.texCoords[unit];
        double s = base.get(index, 0);
        double t = base.get(index, 1);
        double r = base.components > 2 ? base.get(index, 2) : 0;
        double baseS = s, baseT = t, baseR = r;
        for (int i = 0; i < targets.length; i++) {
            float weight = weights[i];
            if (weight == 0) continue;
            VertexArray target = targets[i].texCoords[unit];
            if (target == null) continue;
            s += weight * (target.get(index, 0) - baseS);
            t += weight * (target.get(index, 1) - baseT);
            r += weight * ((target.components > 2 ? target.get(index, 2) : 0) - baseR);
        }
        s = scaleBias[0] * s + scaleBias[1];
        t = scaleBias[0] * t + scaleBias[2];
        r = scaleBias[0] * r + scaleBias[3];
        if (matrix == null) {
            stq[offset] = s;
            stq[offset + 1] = t;
            stq[offset + 2] = 1;
            return;
        }
        stq[offset] = matrix[0] * s + matrix[1] * t + matrix[2] * r + matrix[3];
        stq[offset + 1] = matrix[4] * s + matrix[5] * t + matrix[6] * r + matrix[7];
        stq[offset + 2] = matrix[12] * s + matrix[13] * t + matrix[14] * r + matrix[15];
    }

    // The morphed per-vertex color. The caller uses this only when the base has
    // a color array; otherwise it blends the default color once per draw.
    // A three-component color implies alpha 255.
    int color(int index) {
        VertexArray colors = vertices.colors;
        boolean alpha = colors.components == 4;
        double a = alpha ? colors.get(index, 3) & 255 : 255;
        double r = colors.get(index, 0) & 255;
        double g = colors.get(index, 1) & 255;
        double b = colors.get(index, 2) & 255;
        double baseA = a, baseR = r, baseG = g, baseB = b;
        for (int i = 0; i < targets.length; i++) {
            float weight = weights[i];
            if (weight == 0) continue;
            VertexArray target = targets[i].colors;
            if (target == null) continue;
            double ta = alpha ? target.get(index, 3) & 255 : 255;
            r += weight * ((target.get(index, 0) & 255) - baseR);
            g += weight * ((target.get(index, 1) & 255) - baseG);
            b += weight * ((target.get(index, 2) & 255) - baseB);
            a += weight * (ta - baseA);
        }
        return byteChannel(a) << 24 | byteChannel(r) << 16 | byteChannel(g) << 8 | byteChannel(b);
    }

    // Blended default ARGB; the renderer calls this once per draw when the base
    // has no per-vertex colors.
    int blendDefaultColor() {
        int base = vertices.defaultColor;
        double a = base >>> 24 & 255;
        double r = base >> 16 & 255;
        double g = base >> 8 & 255;
        double b = base & 255;
        double baseA = a, baseR = r, baseG = g, baseB = b;
        for (int i = 0; i < targets.length; i++) {
            float weight = weights[i];
            if (weight == 0) continue;
            int color = targets[i].defaultColor;
            a += weight * ((color >>> 24 & 255) - baseA);
            r += weight * ((color >> 16 & 255) - baseR);
            g += weight * ((color >> 8 & 255) - baseG);
            b += weight * ((color & 255) - baseB);
        }
        return byteChannel(a) << 24 | byteChannel(r) << 16 | byteChannel(g) << 8 | byteChannel(b);
    }

    private static int byteChannel(double value) {
        if (value <= 0) return 0;
        if (value >= 255) return 255;
        return (int) (value + .5);
    }

    // Apply raw target deltas to the decoded base position and the optional base normal.
    void morph(int index, float[] position, float[] normal) {
        for (int i = 0; i < targets.length; i++) {
            float weight = weights[i];
            if (weight == 0) continue;
            VertexBuffer target = targets[i];
            if (target.positions != null && target.positions != vertices.positions) {
                addDelta(index, position, vertices.positions, target.positions,
                         weight * vertices.position[0]);
            }
            if (normal != null && target.normals != null && target.normals != vertices.normals) {
                for (int axis = 0; axis < 3; axis++) {
                    normal[axis] += weight *
                        (target.normals.normalComponent(index, axis) -
                         vertices.normals.normalComponent(index, axis));
                }
            }
        }
    }

    private static void addDelta(int index, float[] value, VertexArray base,
                                 VertexArray target, float weight) {
        for (int axis = 0; axis < 3; axis++) {
            value[axis] += weight * (target.get(index, axis) - base.get(index, axis));
        }
    }

    void references(Vector objects) {
        super.references(objects);
        for (int i = 0; i < targets.length; i++) objects.addElement(targets[i]);
    }

    Object3D newCopy() {
        return new MorphingMesh(vertices, targets, indices, appearances);
    }

    void copyFields(Object3D copy, Hashtable copies) {
        super.copyFields(copy, copies);
        ((MorphingMesh) copy).setWeights(weights);
    }
}
