// SPDX-License-Identifier: GPL-2.0-only
package javax.microedition.m3g;

import java.util.Hashtable;
import java.util.Vector;

public class AnimationTrack extends Object3D {
    public static final int ALPHA = 256;
    public static final int AMBIENT_COLOR = 257;
    public static final int COLOR = 258;
    public static final int CROP = 259;
    public static final int DENSITY = 260;
    public static final int DIFFUSE_COLOR = 261;
    public static final int EMISSIVE_COLOR = 262;
    public static final int FAR_DISTANCE = 263;
    public static final int FIELD_OF_VIEW = 264;
    public static final int INTENSITY = 265;
    public static final int MORPH_WEIGHTS = 266;
    public static final int NEAR_DISTANCE = 267;
    public static final int ORIENTATION = 268;
    public static final int PICKABILITY = 269;
    public static final int SCALE = 270;
    public static final int SHININESS = 271;
    public static final int SPECULAR_COLOR = 272;
    public static final int SPOT_ANGLE = 273;
    public static final int SPOT_EXPONENT = 274;
    public static final int TRANSLATION = 275;
    public static final int VISIBILITY = 276;

    final KeyframeSequence sequence;
    final int property;
    private AnimationController controller;

    public AnimationTrack(KeyframeSequence values, int targetProperty) {
        if (values == null) {
            throw new NullPointerException();
        }
        if (targetProperty < ALPHA || targetProperty > VISIBILITY) {
            throw new IllegalArgumentException("animation property");
        }
        if (!compatibleComponents(targetProperty, values.componentCountInternal())) {
            throw new IllegalArgumentException("animation track component count");
        }
        sequence = values;
        property = targetProperty;
    }

    private static boolean compatibleComponents(int property, int count) {
        switch (property) {
            case COLOR:
            case AMBIENT_COLOR:
            case DIFFUSE_COLOR:
            case EMISSIVE_COLOR:
            case SPECULAR_COLOR:
            case TRANSLATION:
                return count == 3;
            case ORIENTATION:
                return count == 4;
            case CROP:
                return count == 2 || count == 4;
            case SCALE:
                return count == 1 || count == 3;
            case MORPH_WEIGHTS:
                return count > 0;
            default:
                return count == 1;
        }
    }

    public AnimationController getController() {
        synchronized (STATE_LOCK) {
            return controller;
        }
    }

    final AnimationController controllerInternal() {
        return controller;
    }

    public void setController(AnimationController value) {
        synchronized (STATE_LOCK) {
            controller = value;
        }
    }

    public KeyframeSequence getKeyframeSequence() {
        return sequence;
    }

    public int getTargetProperty() {
        return property;
    }

    void references(Vector objects) {
        super.references(objects);
        addReference(objects, controller);
        objects.addElement(sequence);
    }

    Object3D newCopy() {
        return new AnimationTrack(sequence, property);
    }

    void copyFields(Object3D copy, Hashtable copies) {
        super.copyFields(copy, copies);
        ((AnimationTrack) copy).controller = controller;
    }
}
