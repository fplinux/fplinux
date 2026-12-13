// SPDX-License-Identifier: GPL-2.0-only
package javax.microedition.m3g;

import java.util.Hashtable;

public abstract class Node extends Transformable {
    public static final int NONE = 144;
    public static final int ORIGIN = 145;
    public static final int X_AXIS = 146;
    public static final int Y_AXIS = 147;
    public static final int Z_AXIS = 148;

    Node parent;
    boolean rendering = true;
    boolean picking = true;
    int scope = -1;
    float alpha = 1;
    // Alignment targets; align applies them, rendering never does.
    private Node zReference, yReference;
    private int zTarget = NONE, yTarget = NONE;

    Node() {}

    public Node getParent() {
        synchronized (STATE_LOCK) {
            return parent;
        }
    }

    public void setScope(int value) {
        synchronized (STATE_LOCK) {
            scope = value;
        }
    }

    public int getScope() {
        synchronized (STATE_LOCK) {
            return scope;
        }
    }

    public void setAlphaFactor(float factor) {
        if (!(factor >= 0 && factor <= 1)) throw new IllegalArgumentException("alpha factor");
        synchronized (STATE_LOCK) {
            alpha = factor;
        }
    }

    public float getAlphaFactor() {
        synchronized (STATE_LOCK) {
            return alpha;
        }
    }

    public void setAlignment(Node zRef, int zTargetAxis, Node yRef, int yTargetAxis) {
        synchronized (STATE_LOCK) {
            if (zTargetAxis < NONE || zTargetAxis > Z_AXIS || yTargetAxis < NONE ||
                    yTargetAxis > Z_AXIS || zRef == this || yRef == this ||
                    (zRef == yRef && zTargetAxis == yTargetAxis && zTargetAxis != NONE)) {
                throw new IllegalArgumentException("alignment");
            }
            zReference = zRef;
            zTarget = zTargetAxis;
            yReference = yRef;
            yTarget = yTargetAxis;
        }
    }

    // Applies the configured alignments to this node and its descendants. A
    // null reference stands for this node itself, so that descendants with an
    // unset reference can be aligned against it at run time.
    public final void align(Node reference) {
        synchronized (STATE_LOCK) {
            if (reference != null && reference.root() != root()) {
                throw new IllegalArgumentException("alignment reference outside the scene graph");
            }
            alignTree(reference == null ? this : reference);
        }
    }

    // Group and SkinnedMesh extend the traversal to their scene graph children.
    void alignChildren(Node reference) {}

    final void alignTree(Node reference) {
        applyAlignment(reference);
        alignChildren(reference);
    }

    private void applyAlignment(Node commonReference) {
        if (zTarget == NONE && yTarget == NONE) return;
        Node zRef = zTarget == NONE ? null : (zReference != null ? zReference : commonReference);
        Node yRef = yTarget == NONE ? null : (yReference != null ? yReference : commonReference);
        Node root = root();
        if (zRef != null) checkAlignmentTarget(zRef, root);
        if (yRef != null) checkAlignmentTarget(yRef, root);

        float[] zVector = zTarget == NONE ? null : targetVector(zRef, zTarget);
        float[] yVector = yTarget == NONE ? null : targetVector(yRef, yTarget);

        Transform aligned;
        if (yTarget == NONE) {
            aligned = rotationMatrix(shortestRotation(0, 0, 1, zVector));
        } else if (zTarget == NONE) {
            aligned = rotationMatrix(shortestRotation(0, 1, 0, yVector));
        } else {
            // Z is aligned first; the Y rotation is then constrained to the Z
            // axis of the resulting frame.
            float[] zRotation = shortestRotation(0, 0, 1, zVector);
            float[] inverse = { -zRotation[0], -zRotation[1], -zRotation[2], zRotation[3] };
            float[] yInFrame = new float[3];
            rotate(inverse, yVector[0], yVector[1], yVector[2], yInFrame);
            float[] yRotation = shortestRotation(0, 1, 0,
                new float[] { yInFrame[0], yInFrame[1], 0 });
            aligned = rotationMatrix(zRotation);
            aligned.postMultiply(rotationMatrix(yRotation));
        }
        orientation.copyInternal(aligned);
    }

    private void checkAlignmentTarget(Node reference, Node root) {
        if (reference.root() != root) {
            throw new IllegalStateException("alignment reference outside the scene graph");
        }
        for (Node node = reference; node != null; node = node.parent) {
            if (node == this) {
                throw new IllegalStateException("alignment to this node or a descendant");
            }
        }
    }

    // The target frame is the parent coordinate system; the node transform's
    // other components do not participate. Only an ORIGIN target is a point,
    // so only it is measured relative to the aligned node's translation.
    private float[] targetVector(Node reference, int target) {
        // A root has no eligible reference: every other node in its scene graph
        // is a descendant, which checkAlignmentTarget already rejects.
        if (parent == null) throw new IllegalStateException("root alignment frame");
        Transform transform = new Transform();
        if (!reference.transformTo(parent, transform)) {
            throw new IllegalStateException("alignment reference outside the scene graph");
        }
        float[] matrix = transform.matrix;
        if (target == ORIGIN) {
            float[] translation = new float[3];
            translationInternal(translation);
            return new float[] {
                matrix[3] - translation[0],
                matrix[7] - translation[1],
                matrix[11] - translation[2],
            };
        }
        int axis = target - X_AXIS;
        return new float[] { matrix[axis], matrix[4 + axis], matrix[8 + axis] };
    }

    // Shortest rotation from the unit axis to the target direction. An
    // opposite target has no unique path, so a fixed perpendicular axis makes
    // the result deterministic; a zero target leaves the axis unchanged. The
    // intermediates stay in double precision so near-opposite targets do not
    // collapse to an exact half turn.
    private static float[] shortestRotation(float ax, float ay, float az, float[] target) {
        double x = target[0], y = target[1], z = target[2];
        double length = Math.sqrt(x * x + y * y + z * z);
        if (length == 0) return new float[] { 0, 0, 0, 1 };
        x /= length;
        y /= length;
        z /= length;
        double cx = ay * z - az * y;
        double cy = az * x - ax * z;
        double cz = ax * y - ay * x;
        if (cx == 0 && cy == 0 && cz == 0) {
            if (ax * x + ay * y + az * z > 0) return new float[] { 0, 0, 0, 1 };
            float ex = Math.abs(ax) < .9f ? 1 : 0;
            float ey = Math.abs(ax) < .9f ? 0 : 1;
            cx = -az * ey;
            cy = az * ex;
            cz = ax * ey - ay * ex;
            length = Math.sqrt(cx * cx + cy * cy + cz * cz);
            return new float[] {
                (float) (cx / length), (float) (cy / length), (float) (cz / length), 0,
            };
        }
        double w = 1 + ax * x + ay * y + az * z;
        length = Math.sqrt(cx * cx + cy * cy + cz * cz + w * w);
        return new float[] {
            (float) (cx / length), (float) (cy / length), (float) (cz / length),
            (float) (w / length),
        };
    }

    private static Transform rotationMatrix(float[] q) {
        Transform result = new Transform();
        result.postRotateQuat(q[0], q[1], q[2], q[3]);
        return result;
    }

    private static void rotate(float[] q, float x, float y, float z, float[] out) {
        float tx = 2 * (q[1] * z - q[2] * y);
        float ty = 2 * (q[2] * x - q[0] * z);
        float tz = 2 * (q[0] * y - q[1] * x);
        out[0] = x + q[3] * tx + q[1] * tz - q[2] * ty;
        out[1] = y + q[3] * ty + q[2] * tx - q[0] * tz;
        out[2] = z + q[3] * tz + q[0] * ty - q[1] * tx;
    }

    public Node getAlignmentReference(int axis) {
        checkAlignmentAxis(axis);
        synchronized (STATE_LOCK) {
            return axis == Z_AXIS ? zReference : yReference;
        }
    }

    public int getAlignmentTarget(int axis) {
        checkAlignmentAxis(axis);
        synchronized (STATE_LOCK) {
            return axis == Z_AXIS ? zTarget : yTarget;
        }
    }

    private static void checkAlignmentAxis(int axis) {
        if (axis != Y_AXIS && axis != Z_AXIS) throw new IllegalArgumentException("alignment axis");
    }

    public boolean getTransformTo(Node target, Transform transform) {
        if (target == null || transform == null) throw new NullPointerException();
        synchronized (STATE_LOCK) {
            return transformTo(target, transform);
        }
    }

    final boolean transformTo(Node target, Transform transform) {
        if (root() != target.root()) return false;
        Node ancestor = commonAncestor(target);
        Transform toAncestor = transformToAncestor(ancestor);
        Transform fromAncestor = target.transformToAncestor(ancestor);
        // Only the target branch has to be inverted. A singular transform on
        // this branch does not prevent a direct child-to-parent result.
        fromAncestor.invert();
        fromAncestor.postMultiply(toAncestor);
        transform.copyInternal(fromAncestor);
        return true;
    }

    private Node commonAncestor(Node target) {
        for (Node node = this; node != null; node = node.parent) {
            for (Node other = target; other != null; other = other.parent) {
                if (node == other) return node;
            }
        }
        return null;
    }

    // Transformation from this node to the given ancestor, following the
    // actual parent chain instead of composing absolute world matrices.
    private Transform transformToAncestor(Node ancestor) {
        Transform result = new Transform();
        if (this == ancestor) return result;
        Transform local = new Transform();
        for (Node node = this; node != ancestor; node = node.parent) {
            node.compositeTransform(local);
            local.postMultiply(result);
            result.copyInternal(local);
        }
        return result;
    }

    private Node root() {
        Node node = this;
        while (node.parent != null) node = node.parent;
        return node;
    }

    // Tests the node's geometry against a ray given in the coordinates of the
    // picked group, where model maps the node's own coordinates to those of the
    // group. A closer hit replaces the one held in best.
    void pickNode(int pickScope, Transform model, float[] ray, RayIntersection best,
                  Group.CameraPick context) {}

    final void pickWithin(int pickScope, Transform parentModel, float[] ray,
                          RayIntersection best, Group.CameraPick context) {
        synchronized (STATE_LOCK) {
            if (!picking) return;
            Transform model = new Transform();
            compositeTransform(model);
            Transform toGroup = new Transform(parentModel);
            toGroup.postMultiply(model);
            pickNode(pickScope, toGroup, ray, best, context);
        }
    }

    public void setRenderingEnable(boolean enabled) {
        synchronized (STATE_LOCK) {
            rendering = enabled;
        }
    }

    public boolean isRenderingEnabled() {
        synchronized (STATE_LOCK) {
            return rendering;
        }
    }

    public void setPickingEnable(boolean enabled) {
        synchronized (STATE_LOCK) {
            picking = enabled;
        }
    }

    public boolean isPickingEnabled() {
        synchronized (STATE_LOCK) {
            return picking;
        }
    }

    boolean animatable(int property) {
        return property == AnimationTrack.VISIBILITY ||
            property == AnimationTrack.PICKABILITY ||
            property == AnimationTrack.ALPHA || super.animatable(property);
    }

    void animated(int property, float[] values) {
        if (property == AnimationTrack.VISIBILITY) {
            rendering = values[0] >= .5f;
        } else if (property == AnimationTrack.PICKABILITY) {
            picking = values[0] >= .5f;
        } else if (property == AnimationTrack.ALPHA) {
            alpha = Math.min(1, Math.max(0, values[0]));
        } else {
            super.animated(property, values);
        }
    }

    void copyFields(Object3D copy, Hashtable copies) {
        copyNodeFields((Node) copy, copies);
    }

    final void copyNodeFields(Node target, Hashtable copies) {
        super.copyFields(target, copies);
        target.rendering = rendering;
        target.picking = picking;
        target.scope = scope;
        target.alpha = alpha;
        target.zReference = zReference;
        target.zTarget = zTarget;
        target.yReference = yReference;
        target.yTarget = yTarget;
    }

    void remapReferences(Hashtable copies) {
        if (zReference != null) {
            Node copy = (Node) copyOf(copies, zReference);
            if (copy != null) zReference = copy;
        }
        if (yReference != null) {
            Node copy = (Node) copyOf(copies, yReference);
            if (copy != null) yReference = copy;
        }
    }
}
