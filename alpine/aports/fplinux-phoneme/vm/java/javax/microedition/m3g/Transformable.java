// SPDX-License-Identifier: GPL-2.0-only
package javax.microedition.m3g;

import java.util.Hashtable;

public abstract class Transformable extends Object3D {
    final Transform orientation = new Transform();
    final Transform generic = new Transform();
    private float x, y, z;
    private float sx = 1, sy = 1, sz = 1;

    Transformable() {}

    public void setTranslation(float tx, float ty, float tz) {
        synchronized (STATE_LOCK) {
            x = tx;
            y = ty;
            z = tz;
        }
    }

    public void translate(float tx, float ty, float tz) {
        synchronized (STATE_LOCK) {
            x += tx;
            y += ty;
            z += tz;
        }
    }

    public void getTranslation(float[] translation) {
        if (translation.length < 3) throw new IllegalArgumentException("translation");
        synchronized (STATE_LOCK) {
            translation[0] = x;
            translation[1] = y;
            translation[2] = z;
        }
    }

    final void translationInternal(float[] translation) {
        translation[0] = x;
        translation[1] = y;
        translation[2] = z;
    }

    public void setScale(float x, float y, float z) {
        synchronized (STATE_LOCK) {
            sx = x;
            sy = y;
            sz = z;
        }
    }

    public void scale(float x, float y, float z) {
        synchronized (STATE_LOCK) {
            sx *= x;
            sy *= y;
            sz *= z;
        }
    }

    public void getScale(float[] scale) {
        if (scale.length < 3) throw new IllegalArgumentException("scale");
        synchronized (STATE_LOCK) {
            scale[0] = sx;
            scale[1] = sy;
            scale[2] = sz;
        }
    }

    public void setOrientation(float angle, float x, float y, float z) {
        synchronized (STATE_LOCK) {
            Transform updated = new Transform();
            updated.postRotate(angle, x, y, z);
            orientation.copyInternal(updated);
        }
    }

    public void postRotate(float angle, float x, float y, float z) {
        synchronized (STATE_LOCK) {
            orientation.postRotate(angle, x, y, z);
        }
    }

    public void preRotate(float angle, float x, float y, float z) {
        synchronized (STATE_LOCK) {
            Transform rotation = new Transform();
            rotation.postRotate(angle, x, y, z);
            rotation.postMultiply(orientation);
            orientation.copyInternal(rotation);
        }
    }

    public void getOrientation(float[] angleAxis) {
        if (angleAxis.length < 4) throw new IllegalArgumentException("orientation");
        synchronized (STATE_LOCK) {
            float[] matrix = orientation.matrix;
        float trace = matrix[0] + matrix[5] + matrix[10];
        float w;
        if (trace >= 0) {
            float denominator = 2 * (float) Math.sqrt(trace + 1);
            w = .25f * denominator;
            angleAxis[1] = (matrix[9] - matrix[6]) / denominator;
            angleAxis[2] = (matrix[2] - matrix[8]) / denominator;
            angleAxis[3] = (matrix[4] - matrix[1]) / denominator;
        } else {
            // Start with the largest quaternion component near a half-turn.
            int axis = matrix[0] > matrix[5] ? 0 : 1;
            if (matrix[10] > matrix[5 * axis]) axis = 2;
            int first = (axis + 1) % 3;
            int second = (axis + 2) % 3;
            float denominator = 2 * (float) Math.sqrt(1 + matrix[5 * axis] -
                matrix[5 * first] - matrix[5 * second]);
            w = (matrix[4 * second + first] - matrix[4 * first + second]) / denominator;
            angleAxis[axis + 1] = .25f * denominator;
            angleAxis[first + 1] = (matrix[4 * axis + first] + matrix[4 * first + axis]) /
                denominator;
            angleAxis[second + 1] = (matrix[4 * axis + second] + matrix[4 * second + axis]) /
                denominator;
        }

        float length = (float) Math.sqrt(angleAxis[1] * angleAxis[1] +
            angleAxis[2] * angleAxis[2] + angleAxis[3] * angleAxis[3]);
        if (length == 0) {
            angleAxis[0] = 0;
            angleAxis[3] = 1;
            return;
        }
        angleAxis[0] = angleDegrees0(length, Math.abs(w));
        float signedLength = w < 0 ? -length : length;
        for (int i = 1; i <= 3; i++) angleAxis[i] /= signedLength;
        }
    }

    private static native float angleDegrees0(float halfSine, float halfCosine);

    public void setTransform(Transform value) {
        synchronized (STATE_LOCK) {
            if (value == null) {
                generic.identityInternal();
                return;
            }
            // Scene graph nodes keep an affine generic matrix; Texture2D and the
            // immediate mode accept projective ones.
            if (this instanceof Node) {
                float[] matrix = value.matrix;
                if (matrix[12] != 0 || matrix[13] != 0 || matrix[14] != 0 || matrix[15] != 1) {
                    throw new IllegalArgumentException("node matrix bottom row");
                }
            }
            generic.copyInternal(value);
        }
    }

    public void getTransform(Transform result) {
        synchronized (STATE_LOCK) {
            result.copyInternal(generic);
        }
    }

    public void getCompositeTransform(Transform result) {
        synchronized (STATE_LOCK) {
            compositeTransform(result);
        }
    }

    final void compositeTransform(Transform result) {
        result.identityInternal();
        result.postTranslateInternal(x, y, z);
        result.postMultiplyInternal(orientation);
        result.postScaleInternal(sx, sy, sz);
        result.postMultiplyInternal(generic);
    }

    boolean animatable(int property) {
        return property == AnimationTrack.TRANSLATION ||
            property == AnimationTrack.SCALE ||
            property == AnimationTrack.ORIENTATION || super.animatable(property);
    }

    void animated(int property, float[] values) {
        synchronized (STATE_LOCK) {
            switch (property) {
                case AnimationTrack.TRANSLATION:
                    x = values[0];
                    y = values[1];
                    z = values[2];
                    break;
                case AnimationTrack.SCALE:
                    sx = values[0];
                    sy = values.length == 1 ? values[0] : values[1];
                    sz = values.length == 1 ? values[0] : values[2];
                    break;
                case AnimationTrack.ORIENTATION:
                    orientation.identityInternal();
                    // Rescale before taking the norm so small weights do not underflow.
                    float scale = Math.max(Math.max(Math.abs(values[0]), Math.abs(values[1])),
                                           Math.max(Math.abs(values[2]), Math.abs(values[3])));
                    if (scale != 0) {
                        orientation.postRotateQuat(values[0] / scale, values[1] / scale,
                                                   values[2] / scale, values[3] / scale);
                    }
                    break;
                default:
                    super.animated(property, values);
            }
        }
    }

    void copyFields(Object3D copy, Hashtable copies) {
        super.copyFields(copy, copies);
        Transformable target = (Transformable) copy;
        target.x = x;
        target.y = y;
        target.z = z;
        target.sx = sx;
        target.sy = sy;
        target.sz = sz;
        target.orientation.copyInternal(orientation);
        target.generic.copyInternal(generic);
    }
}
