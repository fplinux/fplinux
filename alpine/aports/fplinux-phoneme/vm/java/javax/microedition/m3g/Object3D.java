// SPDX-License-Identifier: GPL-2.0-only
package javax.microedition.m3g;

import java.util.Enumeration;
import java.util.Hashtable;
import java.util.Vector;

public abstract class Object3D {
    static final Object STATE_LOCK = new Object();

    private final Vector tracks = new Vector();
    private int userId;
    private Object userObject;

    Object3D() {}

    public int getUserID() {
        synchronized (STATE_LOCK) {
            return userId;
        }
    }

    public void setUserID(int id) {
        synchronized (STATE_LOCK) {
            userId = id;
        }
    }

    public Object getUserObject() {
        synchronized (STATE_LOCK) {
            return userObject;
        }
    }

    public void setUserObject(Object value) {
        synchronized (STATE_LOCK) {
            userObject = value;
        }
    }

    public int getReferences(Object3D[] result) {
        synchronized (STATE_LOCK) {
            Vector objects = new Vector();
            references(objects);
            if (result != null) {
                if (result.length < objects.size()) throw new IllegalArgumentException("references");
                for (int i = 0; i < objects.size(); i++) result[i] = (Object3D) objects.elementAt(i);
            }
            return objects.size();
        }
    }

    public Object3D find(int id) {
        synchronized (STATE_LOCK) {
            return find(id, new Hashtable());
        }
    }

    private Object3D find(int id, Hashtable visited) {
        if (id == userId) return this;
        if (visited.put(new IdentityKey(this), this) != null) return null;
        Vector objects = new Vector();
        references(objects);
        for (int i = 0; i < objects.size(); i++) {
            Object3D found = ((Object3D) objects.elementAt(i)).find(id, visited);
            if (found != null) return found;
        }
        return null;
    }

    void references(Vector objects) {
        for (int i = 0; i < tracks.size(); i++) objects.addElement(tracks.elementAt(i));
    }

    static void addReference(Vector objects, Object3D value) {
        if (value != null) objects.addElement(value);
    }

    public void addAnimationTrack(AnimationTrack track) {
        synchronized (STATE_LOCK) {
            if (track == null) {
                throw new NullPointerException();
            }
            if (!animatable(track.property)) {
                throw new IllegalArgumentException("animation property for object");
            }
            for (int i = 0; i < tracks.size(); i++) {
                AnimationTrack existing = (AnimationTrack) tracks.elementAt(i);
                if (existing == track) {
                    throw new IllegalArgumentException("duplicate animation track");
                }
                if (existing.property == track.property &&
                        existing.sequence.componentCountInternal() !=
                            track.sequence.componentCountInternal()) {
                    throw new IllegalArgumentException("animation track component count");
                }
            }
            tracks.addElement(track);
        }
    }

    public void removeAnimationTrack(AnimationTrack track) {
        synchronized (STATE_LOCK) {
            for (int i = 0; i < tracks.size(); i++) {
                if (tracks.elementAt(i) == track) {
                    tracks.removeElementAt(i);
                    return;
                }
            }
        }
    }

    public int getAnimationTrackCount() {
        synchronized (STATE_LOCK) {
            return tracks.size();
        }
    }

    public AnimationTrack getAnimationTrack(int index) {
        synchronized (STATE_LOCK) {
            return (AnimationTrack) tracks.elementAt(index);
        }
    }

    public final int animate(int time) {
        synchronized (STATE_LOCK) {
            return animate(time, new Hashtable());
        }
    }

    private int animate(int time, Hashtable visited) {
        if (visited.put(new IdentityKey(this), this) != null) return Integer.MAX_VALUE;
        int nextChange = Integer.MAX_VALUE;
        float[][] values = null;
        for (int index = 0; index < tracks.size(); index++) {
            AnimationTrack track = (AnimationTrack) tracks.elementAt(index);
            AnimationController controller = track.controllerInternal();
            float weight = controller == null ? 0 : controller.weightInternal();
            if (weight == 0) {
                continue;
            }
            int from = controller.activeStartInternal();
            int until = controller.activeEndInternal();
            if (from != until && time < from) {
                nextChange = Math.min(nextChange,
                    (int) Math.min(Integer.MAX_VALUE, (long) from - time));
            } else if (from == until || time < until) {
                if (values == null) {
                    values = new float[AnimationTrack.VISIBILITY - AnimationTrack.ALPHA + 1][];
                }
                track.sequence.validate();
                float[] sample = track.sequence.sample(controller.positionInternal(time));
                int property = track.property - AnimationTrack.ALPHA;
                float[] sum = values[property];
                if (sum == null) {
                    sum = new float[sample.length];
                    values[property] = sum;
                }
                for (int i = 0; i < sum.length; i++) {
                    sum[i] += weight * sample[i];
                }
                nextChange = Math.min(nextChange, 1);
            }
        }
        if (values != null) {
            applyAnimation(values);
        }
        Vector objects = new Vector();
        references(objects);
        for (int i = 0; i < objects.size(); i++) {
            nextChange = Math.min(nextChange, ((Object3D) objects.elementAt(i)).animate(time, visited));
        }
        return nextChange;
    }

    void applyAnimation(float[][] values) {
        for (int i = 0; i < values.length; i++) {
            if (values[i] != null) {
                animated(i + AnimationTrack.ALPHA, values[i]);
            }
        }
    }

    boolean animatable(int property) {
        return false;
    }

    void animated(int property, float[] values) {
        throw new IllegalArgumentException("animation property for object");
    }

    static int channel(float value) {
        return round(Math.min(1, Math.max(0, value)) * 255);
    }

    static int rgb(float[] values) {
        return channel(values[0]) << 16 | channel(values[1]) << 8 | channel(values[2]);
    }

    static int round(float value) {
        return (int) Math.floor((double) value + .5);
    }

    public final Object3D duplicate() {
        synchronized (STATE_LOCK) {
            Hashtable copies = new Hashtable();
            Object3D copy = duplicate(copies);
            // A duplicate set is complete only after every copied object exists, so
            // remap references that pointed inside the set in a second pass.
            for (Enumeration values = copies.elements(); values.hasMoreElements();) {
                ((Object3D) values.nextElement()).remapReferences(copies);
            }
            return copy;
        }
    }

    final Object3D duplicate(Hashtable copies) {
        Object3D copy = copyOf(copies, this);
        if (copy == null) {
            copy = newCopy();
            copies.put(new IdentityKey(this), copy);
            copyFields(copy, copies);
        }
        return copy;
    }

    // The copy map is keyed by object identity: distinct nodes may legally
    // compare equal, and remapping must not fold them into one copy.
    static Object3D copyOf(Hashtable copies, Object3D original) {
        return (Object3D) copies.get(new IdentityKey(original));
    }

    private static final class IdentityKey {
        private final Object3D object;
        private final int hash;

        IdentityKey(Object3D object) {
            this.object = object;
            hash = System.identityHashCode(object);
        }

        public int hashCode() {
            return hash;
        }

        public boolean equals(Object other) {
            return other instanceof IdentityKey && ((IdentityKey) other).object == object;
        }
    }

    abstract Object3D newCopy();

    // Replaces references to objects in an original duplicate set with their
    // copies; every other reference is left as it is.
    void remapReferences(Hashtable copies) {}

    void copyFields(Object3D copy, Hashtable copies) {
        copy.userId = userId;
        copy.userObject = userObject;
        for (int i = 0; i < tracks.size(); i++) {
            copy.tracks.addElement(tracks.elementAt(i));
        }
    }
}
