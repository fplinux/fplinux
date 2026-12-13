// SPDX-License-Identifier: GPL-2.0-only
package javax.microedition.m3g;

import java.util.Hashtable;

public class Camera extends Node {
    public static final int GENERIC = 48;
    public static final int PARALLEL = 49;
    public static final int PERSPECTIVE = 50;
    private static final float MAX_PERSPECTIVE_FOV =
        Float.intBitsToFloat(Float.floatToIntBits(180) - 1);

    final Transform projection = new Transform();
    private int projectionMode = GENERIC;
    private float extent, aspect, near, far;

    public void setPerspective(float fovy, float aspectRatio, float nearPlane,
                               float farPlane) {
        if (fovy <= 0 || fovy >= 180 || aspectRatio <= 0 ||
                nearPlane <= 0 || farPlane <= 0) {
            throw new IllegalArgumentException("perspective projection");
        }
        synchronized (STATE_LOCK) {
            remember(PERSPECTIVE, fovy, aspectRatio, nearPlane, farPlane);
            updateProjection();
        }
    }

    public void setParallel(float height, float aspectRatio, float nearPlane,
                            float farPlane) {
        if (height <= 0 || aspectRatio <= 0) {
            throw new IllegalArgumentException("parallel projection");
        }
        synchronized (STATE_LOCK) {
            remember(PARALLEL, height, aspectRatio, nearPlane, farPlane);
            updateProjection();
        }
    }

    private void updateProjection() {
        float depth = far - near;
        if (depth == 0) {
            // A zero-volume view cannot project any vertices.
            projection.set(new float[16]);
        } else if (projectionMode == PERSPECTIVE) {
            float zoom = 1 / (float) Math.tan(extent * Math.PI / 360);
            projection.set(new float[] {
                zoom / aspect, 0, 0, 0,
                0, zoom, 0, 0,
                0, 0, -(far + near) / depth, -2 * far * near / depth,
                0, 0, -1, 0,
            });
        } else {
            projection.set(new float[] {
                2 / (extent * aspect), 0, 0, 0,
                0, 2 / extent, 0, 0,
                0, 0, -2 / depth, -(far + near) / depth,
                0, 0, 0, 1,
            });
        }
    }

    public void setGeneric(Transform value) {
        synchronized (STATE_LOCK) {
            projection.copyInternal(value);
            projectionMode = GENERIC;
        }
    }

    // A parallel or perspective camera with near == far has a zero view volume.
    boolean hasViewVolume() {
        return projectionMode == GENERIC || near != far;
    }

    public int getProjection(Transform result) {
        synchronized (STATE_LOCK) {
            if (result != null) {
                if (projectionMode != GENERIC && near == far) {
                    throw new ArithmeticException("projection has no volume");
                }
                result.copyInternal(projection);
            }
            return projectionMode;
        }
    }

    // Perspective: field of view, aspect ratio, near and far; parallel: height,
    // aspect ratio, near and far. A generic projection leaves params untouched.
    public int getProjection(float[] params) {
        synchronized (STATE_LOCK) {
            if (params != null) {
                if (params.length < 4) throw new IllegalArgumentException("projection parameters");
                if (projectionMode != GENERIC) {
                    params[0] = extent;
                    params[1] = aspect;
                    params[2] = near;
                    params[3] = far;
                }
            }
            return projectionMode;
        }
    }

    private void remember(int mode, float size, float ratio, float front, float back) {
        projectionMode = mode;
        extent = size;
        aspect = ratio;
        near = front;
        far = back;
    }

    boolean animatable(int property) {
        return isProjectionProperty(property) || super.animatable(property);
    }

    private static boolean isProjectionProperty(int property) {
        return property == AnimationTrack.FIELD_OF_VIEW ||
            property == AnimationTrack.NEAR_DISTANCE ||
            property == AnimationTrack.FAR_DISTANCE;
    }

    void applyAnimation(float[][] values) {
        super.applyAnimation(values);
        // Update the projection once all three parameters have been sampled.
        if (projectionMode != GENERIC &&
                (values[AnimationTrack.FIELD_OF_VIEW - AnimationTrack.ALPHA] != null ||
                 values[AnimationTrack.NEAR_DISTANCE - AnimationTrack.ALPHA] != null ||
                 values[AnimationTrack.FAR_DISTANCE - AnimationTrack.ALPHA] != null)) {
            updateProjection();
        }
    }

    void animated(int property, float[] values) {
        synchronized (STATE_LOCK) {
        if (!isProjectionProperty(property)) {
            super.animated(property, values);
            return;
        }
        if (projectionMode == GENERIC) {
            return;
        }
        float value = values[0];
        if (property == AnimationTrack.FIELD_OF_VIEW) {
            extent = Math.max(Float.MIN_VALUE, value);
            if (projectionMode == PERSPECTIVE) {
                extent = Math.min(MAX_PERSPECTIVE_FOV, extent);
            }
            return;
        }
        if (projectionMode == PERSPECTIVE) {
            value = Math.max(Float.MIN_VALUE, value);
        }
        if (property == AnimationTrack.NEAR_DISTANCE) {
            near = value;
        } else {
            far = value;
        }
        }
    }

    Object3D newCopy() {
        return new Camera();
    }

    void copyFields(Object3D copy, Hashtable copies) {
        super.copyFields(copy, copies);
        Camera target = (Camera) copy;
        target.projection.copyInternal(projection);
        target.remember(projectionMode, extent, aspect, near, far);
    }
}
