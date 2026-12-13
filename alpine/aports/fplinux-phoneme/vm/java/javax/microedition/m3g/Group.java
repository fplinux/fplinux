// SPDX-License-Identifier: GPL-2.0-only
package javax.microedition.m3g;

import java.util.Hashtable;
import java.util.Vector;

public class Group extends Node {
    private final Vector children = new Vector();

    static final class CameraPick {
        final Transform projection;
        final double[] cameraRay; // near-plane xyz and near-to-far direction xyz
        Transform groupToCamera;
        final Transform modelView = new Transform();
        final float ndcX, ndcY;
        final float[] origin = new float[4];
        final float[] reference = new float[4];
        final float[] center = new float[4];
        final double[] geometry = new double[5];

        CameraPick(Camera camera, Transform cameraToGroup, double[] cameraRay,
                   float ndcX, float ndcY) {
            this.projection = camera.projection;
            this.cameraRay = cameraRay;
            this.ndcX = ndcX;
            this.ndcY = ndcY;
            Transform inverse = new Transform(cameraToGroup);
            try {
                inverse.invert();
                groupToCamera = inverse;
            } catch (ArithmeticException singular) {
                groupToCamera = null;
            }
        }
    }

    public void addChild(Node child) {
        synchronized (STATE_LOCK) {
            if (child == null) {
                throw new NullPointerException();
            }
            if (child instanceof World) {
                throw new IllegalArgumentException("world cannot be a child");
            }
            if (child.parent == this) {
                return;
            }
            if (child.parent != null) {
                throw new IllegalArgumentException("node already has a parent");
            }
            for (Node node = this; node != null; node = node.parent) {
                if (node == child) {
                    throw new IllegalArgumentException("group cycle");
                }
            }
            children.addElement(child);
            child.parent = this;
        }
    }

    public void removeChild(Node child) {
        synchronized (STATE_LOCK) {
            if (child == null || child.parent != this) return;
            int index = -1;
            for (int i = 0; i < children.size(); i++) {
                if (children.elementAt(i) == child) {
                    index = i;
                    break;
                }
            }
            if (index < 0) return;
            // Registered bones, including those currently outside the top four,
            // must stay under their SkinnedMesh.
            for (Node ancestor = this; ancestor != null; ancestor = ancestor.parent) {
                if (ancestor instanceof SkinnedMesh &&
                        ((SkinnedMesh) ancestor).hasBoneWithin(child)) {
                    throw new IllegalArgumentException("bone separation");
                }
            }
            children.removeElementAt(index);
            child.parent = null;
        }
    }

    public Node getChild(int index) {
        synchronized (STATE_LOCK) {
            return (Node) children.elementAt(index);
        }
    }

    public int getChildCount() {
        synchronized (STATE_LOCK) {
            return children.size();
        }
    }

    final int childCountInternal() {
        return children.size();
    }

    final Node childInternal(int index) {
        return (Node) children.elementAt(index);
    }

    // The ray starts at (ox, oy, oz) in this group's coordinates and has the
    // distance 1 at one direction vector from there. The group's own transform
    // does not apply. A null ri asks only whether the ray hits anything.
    public boolean pick(int scope, float ox, float oy, float oz, float dx, float dy, float dz,
                        RayIntersection ri) {
        if (dx == 0 && dy == 0 && dz == 0) throw new IllegalArgumentException("pick direction");
        synchronized (STATE_LOCK) {
            return pickRay(scope, new float[] { ox, oy, oz, dx, dy, dz }, ri);
        }
    }

    // The point (x, y) is in the camera's viewport, from (0, 0) at its upper left
    // to (1, 1). The ray starts on the near plane (distance 0) and passes the far
    // plane at distance 1 without ending there.
    public boolean pick(int scope, float x, float y, Camera camera, RayIntersection ri) {
        if (camera == null) throw new NullPointerException();
        synchronized (STATE_LOCK) {
            Transform toGroup = new Transform();
            if (!camera.transformTo(this, toGroup)) {
                throw new IllegalStateException("camera outside the group's scene");
            }
            Transform unproject = new Transform(camera.projection);
            unproject.invert();
            float ndcX = 2 * x - 1, ndcY = 1 - 2 * y;
            float[] ends = new float[8];
            unproject.apply(ndcX, ndcY, -1, 1, ends, 0);
            unproject.apply(ndcX, ndcY, 1, 1, ends, 4);
            double[] cameraRay = new double[6];
            for (int end = 0; end < 8; end += 4) {
                int base = end == 0 ? 0 : 3;
                double w = ends[end + 3];
                cameraRay[base] = ends[end] / w;
                cameraRay[base + 1] = ends[end + 1] / w;
                cameraRay[base + 2] = ends[end + 2] / w;
            }
            for (int axis = 0; axis < 3; axis++) {
                cameraRay[axis + 3] -= cameraRay[axis];
            }
            // Transform the near endpoint as a point and the near-to-far delta as
            // a free vector, so a large group translation cannot cancel the
            // direction. These are the common ray for mesh picking and getRay.
            toGroup.apply((float) cameraRay[0], (float) cameraRay[1], (float) cameraRay[2],
                          1, ends, 0);
            toGroup.apply((float) cameraRay[3], (float) cameraRay[4], (float) cameraRay[5],
                          0, ends, 4);
            float[] ray = {
                ends[0], ends[1], ends[2],
                ends[4], ends[5], ends[6],
            };
            return pickRay(scope, ray, ri,
                new CameraPick(camera, toGroup, cameraRay, ndcX, ndcY));
        }
    }

    private boolean pickRay(int scope, float[] ray, RayIntersection result) {
        synchronized (STATE_LOCK) {
            return pickRay(scope, ray, result, null);
        }
    }

    private boolean pickRay(int scope, float[] ray, RayIntersection result, CameraPick context) {
        if (!picking) return false;
        RayIntersection nearest = new RayIntersection();
        nearest.distance = Float.MAX_VALUE;
        pickNode(scope, new Transform(), ray, nearest, context);
        if (nearest.node == null) return false;
        if (result != null) {
            System.arraycopy(ray, 0, nearest.ray, 0, 6);
            result.set(nearest);
        }
        return true;
    }

    void pickNode(int pickScope, Transform model, float[] ray, RayIntersection best,
                  CameraPick context) {
        synchronized (STATE_LOCK) {
            for (int i = 0; i < children.size(); i++) {
                childInternal(i).pickWithin(pickScope, model, ray, best, context);
            }
        }
    }

    void alignChildren(Node reference) {
        synchronized (STATE_LOCK) {
            for (int i = 0; i < children.size(); i++) {
                ((Node) children.elementAt(i)).alignTree(reference);
            }
        }
    }

    void references(Vector objects) {
        super.references(objects);
        for (int i = 0; i < children.size(); i++) {
            objects.addElement(children.elementAt(i));
        }
    }

    Object3D newCopy() {
        return new Group();
    }

    void copyFields(Object3D copy, Hashtable copies) {
        super.copyFields(copy, copies);
        Group target = (Group) copy;
        for (int i = 0; i < children.size(); i++) {
            target.addChild((Node) childInternal(i).duplicate(copies));
        }
    }
}
