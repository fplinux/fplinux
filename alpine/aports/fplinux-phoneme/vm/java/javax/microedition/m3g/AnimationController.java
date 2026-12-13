// SPDX-License-Identifier: GPL-2.0-only
package javax.microedition.m3g;

import java.util.Hashtable;

public class AnimationController extends Object3D {
    private int lower, upper;
    private float speed = 1, weight = 1, reference;
    private int referenceTime;

    public void setActiveInterval(int first, int last) {
        if (first > last) {
            throw new IllegalArgumentException("animation interval");
        }
        synchronized (STATE_LOCK) {
            lower = first;
            upper = last;
        }
    }

    public int getActiveIntervalStart() {
        synchronized (STATE_LOCK) {
            return lower;
        }
    }

    public int getActiveIntervalEnd() {
        synchronized (STATE_LOCK) {
            return upper;
        }
    }

    public void setPosition(float position, int worldTime) {
        synchronized (STATE_LOCK) {
            reference = position;
            referenceTime = worldTime;
        }
    }

    public int getRefWorldTime() {
        synchronized (STATE_LOCK) {
            return referenceTime;
        }
    }

    public float getPosition(int worldTime) {
        synchronized (STATE_LOCK) {
            return reference + speed * ((long) worldTime - referenceTime);
        }
    }

    public void setSpeed(float value, int worldTime) {
        synchronized (STATE_LOCK) {
            reference += speed * ((long) worldTime - referenceTime);
            referenceTime = worldTime;
            speed = value;
        }
    }

    public float getSpeed() {
        synchronized (STATE_LOCK) {
            return speed;
        }
    }

    public void setWeight(float value) {
        if (value < 0) {
            throw new IllegalArgumentException("animation weight");
        }
        synchronized (STATE_LOCK) {
            weight = value;
        }
    }

    public float getWeight() {
        synchronized (STATE_LOCK) {
            return weight;
        }
    }

    final float weightInternal() { return weight; }
    final int activeStartInternal() { return lower; }
    final int activeEndInternal() { return upper; }
    final float positionInternal(int worldTime) {
        return reference + speed * ((long) worldTime - referenceTime);
    }

    Object3D newCopy() {
        return new AnimationController();
    }

    void copyFields(Object3D copy, Hashtable copies) {
        super.copyFields(copy, copies);
        AnimationController target = (AnimationController) copy;
        target.lower = lower;
        target.upper = upper;
        target.speed = speed;
        target.weight = weight;
        target.reference = reference;
        target.referenceTime = referenceTime;
    }
}
