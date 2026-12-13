// SPDX-License-Identifier: GPL-2.0-only
package javax.microedition.m3g;

import java.util.Hashtable;

public class Light extends Node {
    public static final int AMBIENT = 128;
    public static final int DIRECTIONAL = 129;
    public static final int OMNI = 130;
    public static final int SPOT = 131;

    int mode = DIRECTIONAL;
    int color = 0xffffff;
    float intensity = 1;
    private float constant = 1, linear, quadratic;
    private float spotAngle = 45, spotExponent;

    public void setMode(int value) {
        if (value < AMBIENT || value > SPOT) {
            throw new IllegalArgumentException("light mode");
        }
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

    public void setIntensity(float value) {
        synchronized (STATE_LOCK) { intensity = value; }
    }

    public float getIntensity() {
        synchronized (STATE_LOCK) { return intensity; }
    }

    public void setAttenuation(float constantTerm, float linearTerm, float quadraticTerm) {
        if (constantTerm < 0 || linearTerm < 0 || quadraticTerm < 0 ||
                (constantTerm == 0 && linearTerm == 0 && quadraticTerm == 0)) {
            throw new IllegalArgumentException("light attenuation");
        }
        synchronized (STATE_LOCK) {
            constant = constantTerm;
            linear = linearTerm;
            quadratic = quadraticTerm;
        }
    }

    public float getConstantAttenuation() {
        synchronized (STATE_LOCK) { return constant; }
    }

    public float getLinearAttenuation() {
        synchronized (STATE_LOCK) { return linear; }
    }

    public float getQuadraticAttenuation() {
        synchronized (STATE_LOCK) { return quadratic; }
    }

    public void setSpotAngle(float angle) {
        if (!(angle >= 0 && angle <= 90)) throw new IllegalArgumentException("spot angle");
        synchronized (STATE_LOCK) { spotAngle = angle; }
    }

    public float getSpotAngle() {
        synchronized (STATE_LOCK) { return spotAngle; }
    }

    public void setSpotExponent(float exponent) {
        if (!(exponent >= 0 && exponent <= 128)) throw new IllegalArgumentException("spot exponent");
        synchronized (STATE_LOCK) { spotExponent = exponent; }
    }

    public float getSpotExponent() {
        synchronized (STATE_LOCK) { return spotExponent; }
    }

    final float constantInternal() { return constant; }
    final float linearInternal() { return linear; }
    final float quadraticInternal() { return quadratic; }
    final float spotAngleInternal() { return spotAngle; }
    final float spotExponentInternal() { return spotExponent; }

    boolean animatable(int property) {
        return property == AnimationTrack.COLOR ||
            property == AnimationTrack.INTENSITY ||
            property == AnimationTrack.SPOT_ANGLE ||
            property == AnimationTrack.SPOT_EXPONENT || super.animatable(property);
    }

    void animated(int property, float[] values) {
        if (property == AnimationTrack.COLOR) {
            color = rgb(values);
        } else if (property == AnimationTrack.INTENSITY) {
            intensity = values[0];
        } else if (property == AnimationTrack.SPOT_ANGLE) {
            spotAngle = Math.min(90, Math.max(0, values[0]));
        } else if (property == AnimationTrack.SPOT_EXPONENT) {
            spotExponent = Math.min(128, Math.max(0, values[0]));
        } else {
            super.animated(property, values);
        }
    }

    Object3D newCopy() {
        return new Light();
    }

    void copyFields(Object3D copy, Hashtable copies) {
        super.copyFields(copy, copies);
        Light target = (Light) copy;
        target.mode = mode;
        target.color = color;
        target.intensity = intensity;
        target.constant = constant;
        target.linear = linear;
        target.quadratic = quadratic;
        target.spotAngle = spotAngle;
        target.spotExponent = spotExponent;
    }
}
