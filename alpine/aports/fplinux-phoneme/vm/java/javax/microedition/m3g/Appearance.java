// SPDX-License-Identifier: GPL-2.0-only
package javax.microedition.m3g;

import java.util.Hashtable;
import java.util.Vector;

public class Appearance extends Object3D {
    final Texture2D[] textures = new Texture2D[2];
    Material material;
    Fog fog;
    PolygonMode polygon;
    CompositingMode compositing;
    int layer;

    public void setPolygonMode(PolygonMode value) {
        synchronized (STATE_LOCK) {
            polygon = value;
        }
    }

    public PolygonMode getPolygonMode() {
        synchronized (STATE_LOCK) {
            return polygon;
        }
    }

    public void setTexture(int index, Texture2D value) {
        synchronized (STATE_LOCK) {
            textures[index] = value;
        }
    }

    public Texture2D getTexture(int index) {
        synchronized (STATE_LOCK) {
            return textures[index];
        }
    }

    public void setCompositingMode(CompositingMode value) {
        synchronized (STATE_LOCK) {
            compositing = value;
        }
    }

    public CompositingMode getCompositingMode() {
        synchronized (STATE_LOCK) {
            return compositing;
        }
    }

    public Material getMaterial() {
        synchronized (STATE_LOCK) {
            return material;
        }
    }

    public void setMaterial(Material value) {
        synchronized (STATE_LOCK) {
            material = value;
        }
    }

    public void setLayer(int index) {
        if (index < -63 || index > 64) throw new IllegalArgumentException("appearance layer");
        synchronized (STATE_LOCK) {
            layer = index;
        }
    }

    public int getLayer() {
        synchronized (STATE_LOCK) {
            return layer;
        }
    }

    public void setFog(Fog value) {
        synchronized (STATE_LOCK) {
            fog = value;
        }
    }

    public Fog getFog() {
        synchronized (STATE_LOCK) {
            return fog;
        }
    }

    void references(Vector objects) {
        super.references(objects);
        addReference(objects, material);
        addReference(objects, fog);
        addReference(objects, polygon);
        addReference(objects, compositing);
        for (int i = 0; i < textures.length; i++) addReference(objects, textures[i]);
    }

    Object3D newCopy() {
        return new Appearance();
    }

    void copyFields(Object3D copy, Hashtable copies) {
        super.copyFields(copy, copies);
        Appearance target = (Appearance) copy;
        target.material = material;
        target.fog = fog;
        target.polygon = polygon;
        target.compositing = compositing;
        target.layer = layer;
        System.arraycopy(textures, 0, target.textures, 0, textures.length);
    }
}
