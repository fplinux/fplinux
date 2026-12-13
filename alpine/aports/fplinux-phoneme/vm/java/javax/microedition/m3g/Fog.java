// SPDX-License-Identifier: GPL-2.0-only
package javax.microedition.m3g;

import java.util.Hashtable;

public class Fog extends Object3D {
    public static final int EXPONENTIAL = 80;
    public static final int LINEAR = 81;

    private int mode = LINEAR;
    private int color;
    private float near, far = 1, density = 1;

    public void setMode(int value) {
        if (value != EXPONENTIAL && value != LINEAR) throw new IllegalArgumentException("fog mode");
        synchronized (STATE_LOCK) { mode = value; }
    }

    public int getMode() {
        synchronized (STATE_LOCK) { return mode; }
    }

    public void setColor(int rgb) {
        synchronized (STATE_LOCK) { color = rgb & 0x00ffffff; }
    }

    public int getColor() {
        synchronized (STATE_LOCK) { return color; }
    }

    final int colorInternal() { return color; }

    public void setLinear(float from, float to) {
        synchronized (STATE_LOCK) { near = from; far = to; }
    }

    public float getNearDistance() {
        synchronized (STATE_LOCK) { return near; }
    }

    public float getFarDistance() {
        synchronized (STATE_LOCK) { return far; }
    }

    public void setDensity(float value) {
        if (!(value >= 0)) throw new IllegalArgumentException("fog density");
        synchronized (STATE_LOCK) { density = value; }
    }

    public float getDensity() {
        synchronized (STATE_LOCK) { return density; }
    }

    float visibility(float distance) {
        if (mode == EXPONENTIAL) return exp0(-distance * density);
        if (near == far) return distance <= near ? 1 : 0;
        return Math.max(0, Math.min(1, (far - distance) / (far - near)));
    }

    Object3D newCopy() {
        return new Fog();
    }

    boolean animatable(int property) {
        return property == AnimationTrack.COLOR ||
            property == AnimationTrack.DENSITY ||
            property == AnimationTrack.NEAR_DISTANCE ||
            property == AnimationTrack.FAR_DISTANCE;
    }

    void animated(int property, float[] values) {
        synchronized (STATE_LOCK) {
        if (property == AnimationTrack.COLOR) {
            color = rgb(values);
        } else if (property == AnimationTrack.DENSITY) {
            density = Math.max(0, values[0]);
        } else if (property == AnimationTrack.NEAR_DISTANCE) {
            near = values[0];
        } else {
            far = values[0];
        }
        }
    }

    void copyFields(Object3D copy, Hashtable copies) {
        super.copyFields(copy, copies);
        Fog target = (Fog) copy;
        target.mode = mode;
        target.color = color;
        target.near = near;
        target.far = far;
        target.density = density;
    }

    private static native float exp0(float value);
}
