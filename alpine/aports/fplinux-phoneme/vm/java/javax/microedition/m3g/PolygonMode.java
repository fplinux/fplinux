// SPDX-License-Identifier: GPL-2.0-only
package javax.microedition.m3g;

import java.util.Hashtable;

public class PolygonMode extends Object3D {
    public static final int CULL_BACK = 160;
    public static final int CULL_FRONT = 161;
    public static final int CULL_NONE = 162;
    public static final int SHADE_FLAT = 164;
    public static final int SHADE_SMOOTH = 165;
    public static final int WINDING_CCW = 168;
    public static final int WINDING_CW = 169;

    int culling = CULL_BACK;
    int shading = SHADE_SMOOTH;
    int winding = WINDING_CCW;
    boolean perspective;
    boolean twoSidedLighting, localCameraLighting;

    public void setPerspectiveCorrectionEnable(boolean enabled) {
        synchronized (STATE_LOCK) { perspective = enabled; }
    }

    public boolean isPerspectiveCorrectionEnabled() {
        synchronized (STATE_LOCK) { return perspective; }
    }

    public void setLocalCameraLightingEnable(boolean enabled) {
        synchronized (STATE_LOCK) { localCameraLighting = enabled; }
    }

    public boolean isLocalCameraLightingEnabled() {
        synchronized (STATE_LOCK) { return localCameraLighting; }
    }

    public void setTwoSidedLightingEnable(boolean enabled) {
        synchronized (STATE_LOCK) { twoSidedLighting = enabled; }
    }

    public boolean isTwoSidedLightingEnabled() {
        synchronized (STATE_LOCK) { return twoSidedLighting; }
    }

    public void setWinding(int mode) {
        if (mode != WINDING_CCW && mode != WINDING_CW) {
            throw new IllegalArgumentException("winding mode");
        }
        synchronized (STATE_LOCK) { winding = mode; }
    }

    public int getWinding() {
        synchronized (STATE_LOCK) { return winding; }
    }

    public void setCulling(int mode) {
        if (mode < CULL_BACK || mode > CULL_NONE) {
            throw new IllegalArgumentException("culling mode");
        }
        synchronized (STATE_LOCK) { culling = mode; }
    }

    public int getCulling() {
        synchronized (STATE_LOCK) { return culling; }
    }

    public void setShading(int mode) {
        if (mode != SHADE_FLAT && mode != SHADE_SMOOTH) {
            throw new IllegalArgumentException("shading mode");
        }
        synchronized (STATE_LOCK) { shading = mode; }
    }

    public int getShading() {
        synchronized (STATE_LOCK) { return shading; }
    }

    Object3D newCopy() {
        return new PolygonMode();
    }

    void copyFields(Object3D copy, Hashtable copies) {
        super.copyFields(copy, copies);
        PolygonMode target = (PolygonMode) copy;
        target.culling = culling;
        target.shading = shading;
        target.winding = winding;
        target.perspective = perspective;
        target.twoSidedLighting = twoSidedLighting;
        target.localCameraLighting = localCameraLighting;
    }
}
