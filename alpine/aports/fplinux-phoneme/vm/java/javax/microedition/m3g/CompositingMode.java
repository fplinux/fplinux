// SPDX-License-Identifier: GPL-2.0-only
package javax.microedition.m3g;

import java.util.Hashtable;

public class CompositingMode extends Object3D {
    public static final int ALPHA = 64;
    public static final int ALPHA_ADD = 65;
    public static final int MODULATE = 66;
    public static final int MODULATE_X2 = 67;
    public static final int REPLACE = 68;

    boolean depthTest = true, depthWrite = true;
    boolean colorWrite = true, alphaWrite = true;
    int blend = REPLACE;
    float alphaThreshold, depthOffsetFactor, depthOffsetUnits;

    public void setDepthTestEnable(boolean enabled) {
        synchronized (STATE_LOCK) { depthTest = enabled; }
    }

    public boolean isDepthTestEnabled() {
        synchronized (STATE_LOCK) { return depthTest; }
    }

    public void setDepthWriteEnable(boolean enabled) {
        synchronized (STATE_LOCK) { depthWrite = enabled; }
    }

    public boolean isDepthWriteEnabled() {
        synchronized (STATE_LOCK) { return depthWrite; }
    }

    public void setColorWriteEnable(boolean enabled) {
        synchronized (STATE_LOCK) { colorWrite = enabled; }
    }

    public boolean isColorWriteEnabled() {
        synchronized (STATE_LOCK) { return colorWrite; }
    }

    public void setAlphaWriteEnable(boolean enabled) {
        synchronized (STATE_LOCK) { alphaWrite = enabled; }
    }

    public boolean isAlphaWriteEnabled() {
        synchronized (STATE_LOCK) { return alphaWrite; }
    }

    public void setDepthOffset(float factor, float units) {
        synchronized (STATE_LOCK) { depthOffsetFactor = factor; depthOffsetUnits = units; }
    }

    public float getDepthOffsetFactor() {
        synchronized (STATE_LOCK) { return depthOffsetFactor; }
    }

    public float getDepthOffsetUnits() {
        synchronized (STATE_LOCK) { return depthOffsetUnits; }
    }

    public float getAlphaThreshold() {
        synchronized (STATE_LOCK) { return alphaThreshold; }
    }

    public int getBlending() {
        synchronized (STATE_LOCK) { return blend; }
    }

    public void setAlphaThreshold(float threshold) {
        if (!(threshold >= 0 && threshold <= 1)) {
            throw new IllegalArgumentException("alpha threshold");
        }
        synchronized (STATE_LOCK) { alphaThreshold = threshold; }
    }

    public void setBlending(int mode) {
        if (mode < ALPHA || mode > REPLACE) throw new IllegalArgumentException("blending mode");
        synchronized (STATE_LOCK) { blend = mode; }
    }

    Object3D newCopy() {
        return new CompositingMode();
    }

    void copyFields(Object3D copy, Hashtable copies) {
        super.copyFields(copy, copies);
        CompositingMode target = (CompositingMode) copy;
        target.depthTest = depthTest;
        target.depthWrite = depthWrite;
        target.colorWrite = colorWrite;
        target.alphaWrite = alphaWrite;
        target.blend = blend;
        target.alphaThreshold = alphaThreshold;
        target.depthOffsetFactor = depthOffsetFactor;
        target.depthOffsetUnits = depthOffsetUnits;
    }
}
