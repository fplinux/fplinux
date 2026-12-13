// SPDX-License-Identifier: GPL-2.0-only
package javax.microedition.m3g;

import java.util.Hashtable;
import java.util.Vector;

public class World extends Group {
    private Camera activeCamera;
    private Background background;

    public Camera getActiveCamera() {
        synchronized (STATE_LOCK) {
            return activeCamera;
        }
    }

    public void setActiveCamera(Camera camera) {
        if (camera == null) throw new NullPointerException();
        synchronized (STATE_LOCK) {
            activeCamera = camera;
        }
    }

    public Background getBackground() {
        synchronized (STATE_LOCK) {
            return background;
        }
    }

    public void setBackground(Background value) {
        synchronized (STATE_LOCK) {
            background = value;
        }
    }

    final Camera activeCameraInternal() {
        return activeCamera;
    }

    final Background backgroundInternal() {
        return background;
    }

    void references(Vector objects) {
        super.references(objects);
        addReference(objects, activeCamera);
        addReference(objects, background);
    }

    Object3D newCopy() {
        return new World();
    }

    void copyFields(Object3D copy, Hashtable copies) {
        super.copyFields(copy, copies);
        World target = (World) copy;
        Camera mapped = activeCamera == null ? null : (Camera) copyOf(copies, activeCamera);
        target.activeCamera = mapped == null ? activeCamera : mapped;
        target.background = background;
    }
}
